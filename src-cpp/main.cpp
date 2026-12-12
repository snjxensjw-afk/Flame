#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <curl/curl.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <nlohmann/json.hpp>
#include <pqxx/pqxx>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <condition_variable>
#include <charconv>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>
#include <vector>
#include <memory>
#include <sys/socket.h>
#include <sys/time.h>

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using tcp = asio::ip::tcp;
using json = nlohmann::json;

static std::atomic<bool> stop_requested{false};
static std::mutex shutdown_mutex;
static std::condition_variable shutdown_cv;
static void request_shutdown(int) { stop_requested.store(true); }

static std::string env(const char* key, const std::string& fallback = "") {
    const char* value = std::getenv(key);
    return value ? value : fallback;
}
static std::string url_decode(const std::string& value) {
    std::string out;
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '%' && i + 2 < value.size()) {
            try { out.push_back(static_cast<char>(std::stoi(value.substr(i + 1, 2), nullptr, 16))); i += 2; }
            catch (...) { out.push_back(value[i]); }
        } else if (value[i] == '+') out.push_back(' ');
        else out.push_back(value[i]);
    }
    return out;
}
static std::map<std::string,std::string> parse_query(const std::string& query) {
    std::map<std::string,std::string> result;
    std::stringstream stream(query); std::string part;
    while (std::getline(stream, part, '&')) {
        auto pos = part.find('=');
        result[url_decode(part.substr(0,pos))] = pos == std::string::npos ? "" : url_decode(part.substr(pos+1));
    }
    return result;
}
static std::string html_page(const std::string& title, const std::string& body) {
    return "<!doctype html><html lang=\"ru\"><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width\"><title>" + title + "</title><body><main>" + body + "</main></body></html>";
}
static std::string hex(const unsigned char* data, unsigned int length) {
    static const char* digits = "0123456789abcdef";
    std::string out(length * 2, '0');
    for (unsigned int i=0;i<length;++i) { out[i*2]=digits[data[i]>>4]; out[i*2+1]=digits[data[i]&15]; }
    return out;
}
static std::vector<unsigned char> hmac_sha256(const unsigned char* key, int key_len, const std::string& data) {
    unsigned char digest[EVP_MAX_MD_SIZE]; unsigned int len=0;
    HMAC(EVP_sha256(), key, key_len, reinterpret_cast<const unsigned char*>(data.data()), data.size(), digest, &len);
    return {digest, digest+len};
}
static bool verify_init_data(const std::string& init_data, const std::string& bot_token, json& user) {
    if (init_data.empty() || init_data.size() > 8192 || bot_token.empty()) return false;
    auto values = parse_query(init_data);
    auto hash_it = values.find("hash"), auth_it = values.find("auth_date"), user_it = values.find("user");
    if (hash_it == values.end() || auth_it == values.end() || user_it == values.end()) return false;
    long long auth_date=0;
    try { auth_date=std::stoll(auth_it->second); } catch (...) { return false; }
    const auto now=std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    if (auth_date > static_cast<long long>(now) + 30 || static_cast<long long>(now) - auth_date > 86400) return false;
    std::string check;
    for (const auto& [key,value] : values) {
        if (key == "hash") continue;
        if (!check.empty()) check += "\n";
        check += key + "=" + value;
    }
    const std::string webapp_key="WebAppData";
    auto secret=hmac_sha256(reinterpret_cast<const unsigned char*>(webapp_key.data()), webapp_key.size(), bot_token);
    auto expected=hmac_sha256(secret.data(), static_cast<int>(secret.size()), check);
    const auto supplied=hash_it->second;
    const auto expected_hex=hex(expected.data(),static_cast<unsigned int>(expected.size()));
    if (supplied.size()!=expected_hex.size() || CRYPTO_memcmp(supplied.data(),expected_hex.data(),expected_hex.size())!=0) return false;
    try { user=json::parse(user_it->second); return user.contains("id") && user["id"].is_number_integer(); }
    catch (...) { return false; }
}
static long long optional_positive_env(const char* key) {
    const auto value=env(key);
    if(value.empty()) return 0;
    std::size_t used=0;
    const auto parsed=std::stoll(value,&used);
    if(used!=value.size() || parsed<=0) throw std::runtime_error(std::string(key)+" must be a positive integer when configured");
    return parsed;
}
static long long restore_window_hours() {
    const auto value=env("FLAME_RESTORE_WINDOW_HOURS","24");
    std::size_t used=0;
    const auto parsed=std::stoll(value,&used);
    if(used!=value.size() || parsed<1 || parsed>168) throw std::runtime_error("FLAME_RESTORE_WINDOW_HOURS must be between 1 and 168");
    return parsed;
}
static std::string plural_ru(long long n,const char* one,const char* few,const char* many) {
    const auto x=n%100;
    if(x>=11 && x<=14) return many;
    switch(n%10) { case 1:return one; case 2:case 3:case 4:return few; default:return many; }
}
static std::string duration_label(int days) {
    if(days<=0) return "0 дней";
    int left=days;
    const int years=left/365; left%=365;
    const int months=left/30; left%=30;
    const int weeks=left/7; left%=7;
    std::vector<std::string> parts;
    if(years) parts.push_back(std::to_string(years)+" "+plural_ru(years,"год","года","лет"));
    if(months) parts.push_back(std::to_string(months)+" "+plural_ru(months,"месяц","месяца","месяцев"));
    if(weeks) parts.push_back(std::to_string(weeks)+" "+plural_ru(weeks,"неделя","недели","недель"));
    if(left || parts.empty()) parts.push_back(std::to_string(left)+" "+plural_ru(left,"день","дня","дней"));
    std::string out;
    for(const auto& part:parts) { if(!out.empty()) out+=" "; out+=part; }
    return out;
}
static std::string db_url() {
    auto url=env("DATABASE_URL");
    // libpq accepts PostgreSQL URI values directly.
    return url;
}
static void db_migrate() {
    pqxx::connection conn(db_url());
    pqxx::work tx(conn);
    tx.exec("SELECT pg_advisory_xact_lock(781245901)");
    tx.exec("CREATE TABLE IF NOT EXISTS flame_schema_migrations (version INTEGER PRIMARY KEY, applied_at TIMESTAMPTZ NOT NULL DEFAULT NOW())");
    const std::vector<std::pair<int,std::string>> migrations = {
        {1, "migrations/001_initial.sql"},
        {2, "migrations/002_member_daily_eligibility.sql"},
        {3, "migrations/003_support_rate_limit_index.sql"},
        {4, "migrations/004_telegram_update_retention_index.sql"},
        {5, "migrations/005_support_update_idempotency.sql"},
        {6, "migrations/006_streak_restore_and_wallet_safety.sql"},
        {7, "migrations/007_support_outbox_and_replies.sql"},
        {8, "migrations/008_support_delivery_reliability.sql"},
        {9, "migrations/009_persistent_achievements.sql"}
    };
    for (const auto& [version, path] : migrations) {
        auto applied=tx.exec_params("SELECT 1 FROM flame_schema_migrations WHERE version=$1",version);
        if (!applied.empty()) continue;
        std::ifstream file(path);
        if (!file) throw std::runtime_error("Cannot open migration: " + path);
        std::stringstream sql; sql << file.rdbuf();
        tx.exec(sql.str());
        tx.exec_params("INSERT INTO flame_schema_migrations(version) VALUES($1)",version);
    }
    tx.commit();
}
static std::size_t curl_write(void* contents, std::size_t size, std::size_t nmemb, void* userp) {
    auto* out=static_cast<std::string*>(userp); out->append(static_cast<char*>(contents),size*nmemb); return size*nmemb;
}
static json telegram_call(const std::string& method, const json& payload) {
    const auto token=env("BOT_TOKEN");
    if (token.empty()) return json{{"ok",false},{"description","BOT_TOKEN is not configured"}};
    CURL* curl=curl_easy_init();
    if (!curl) return json{{"ok",false},{"description","curl init failed"}};
    auto api_base=env("TELEGRAM_API_BASE_URL","https://api.telegram.org");
    while(!api_base.empty() && api_base.back()=='/') api_base.pop_back();
    const std::string url=api_base+"/bot"+token+"/"+method;
    const std::string body=payload.dump(); std::string response;
    struct curl_slist* headers=nullptr; headers=curl_slist_append(headers,"Content-Type: application/json");
    curl_easy_setopt(curl,CURLOPT_URL,url.c_str());
    curl_easy_setopt(curl,CURLOPT_HTTPHEADER,headers);
    curl_easy_setopt(curl,CURLOPT_POSTFIELDS,body.c_str());
    curl_easy_setopt(curl,CURLOPT_WRITEFUNCTION,curl_write);
    curl_easy_setopt(curl,CURLOPT_WRITEDATA,&response);
    curl_easy_setopt(curl,CURLOPT_TIMEOUT,15L);
    const auto code=curl_easy_perform(curl);
    curl_slist_free_all(headers); curl_easy_cleanup(curl);
    if (code!=CURLE_OK) return json{{"ok",false},{"description",curl_easy_strerror(code)}};
    try { return json::parse(response); } catch (...) { return json{{"ok",false},{"description","Invalid Telegram response"}}; }
}
static void send_message(long long chat_id, const std::string& text, const json& markup=json::object()) {
    if(env("FLAME_DISABLE_TELEGRAM_OUTBOUND")=="1") return;
    json payload={{"chat_id",chat_id},{"text",text}};
    if (!markup.empty()) payload["reply_markup"]=markup;
    auto result=telegram_call("sendMessage",payload);
    if (!result.value("ok",false)) std::cerr << "Telegram sendMessage failed: " << result.dump() << std::endl;
}
static std::string public_api_url() {
    auto url=env("PUBLIC_API_URL");
    if(url.empty()) url=env("RENDER_EXTERNAL_URL");
    while(!url.empty() && url.back()=='/') url.pop_back();
    return url;
}
static json main_keyboard() {
    json rows=json::array();
    const auto api=public_api_url();
    auto webapp=env("WEBAPP_URL");
    if(webapp.empty() && !api.empty()) webapp=api+"/app";
    if (!webapp.empty()) rows.push_back(json::array({json{{"text","🚀 Зайти во Flame"},{"web_app",{{"url",webapp}}}}}));
    rows.push_back(json::array({json{{"text","💬 Поддержка"},{"callback_data","support:start"}}}));
    if (!api.empty()) {
        rows.push_back(json::array({json{{"text","📜 Правила"},{"url",api+"/legal/terms"}}}));
        rows.push_back(json::array({json{{"text","🔒 Конфиденциальность"},{"url",api+"/legal/privacy"}}}));
    }
    return json{{"inline_keyboard",rows}};
}
static void configure_menu_button() {
    auto webapp=env("WEBAPP_URL");
    if(webapp.empty()) {
        const auto api=public_api_url();
        if(!api.empty()) webapp=api+"/app";
    }
    if(webapp.empty()) return;
    const auto result=telegram_call("setChatMenuButton",{
        {"menu_button",{{"type","web_app"},{"text","🔥 Flame"},{"web_app",{{"url",webapp}}}}}
    });
    if(!result.value("ok",false))
        std::cerr<<"Telegram setChatMenuButton failed: "<<result.dump()<<std::endl;
    const auto commands=telegram_call("setMyCommands",{
        {"commands",json::array({
            json{{"command","start"},{"description","Открыть Flame"}},
            json{{"command","help"},{"description","Помощь"}},
            json{{"command","join"},{"description","Присоединиться к огоньку"}},
            json{{"command","leave"},{"description","Выйти из огонька"}},
            json{{"command","status"},{"description","Показать серию"}}
        })}
    });
    if(!commands.value("ok",false))
        std::cerr<<"Telegram setMyCommands failed: "<<commands.dump()<<std::endl;
}
static void upsert_user(pqxx::work& tx, const json& from) {
    const auto id=std::to_string(from.at("id").get<long long>());
    const auto username=from.value("username",std::string{});
    const auto first=from.value("first_name",std::string{});
    const auto last=from.value("last_name",std::string{});
    tx.exec_params("INSERT INTO flame_users(telegram_id,username,first_name,last_name) VALUES($1,$2,$3,$4) ON CONFLICT(telegram_id) DO UPDATE SET username=NULLIF(EXCLUDED.username,''),first_name=EXCLUDED.first_name,last_name=NULLIF(EXCLUDED.last_name,''),updated_at=NOW()",id,username,first,last);
}

static long long wallet_adjust(pqxx::work& tx, long long user_id, long long delta,
                               const std::string& reason, const std::string& idempotency_key) {
    if (delta == 0 || reason.empty() || idempotency_key.empty() || idempotency_key.size() > 160)
        throw std::invalid_argument("Invalid wallet transaction");
    tx.exec_params("SELECT pg_advisory_xact_lock(hashtext($1))", idempotency_key);
    auto previous = tx.exec_params("SELECT user_id,delta,reason,balance_after FROM flame_wallet_transactions WHERE idempotency_key=$1", idempotency_key);
    if (!previous.empty()) {
        if (previous[0]["user_id"].as<long long>() != user_id ||
            previous[0]["delta"].as<long long>() != delta ||
            previous[0]["reason"].as<std::string>() != reason)
            throw std::runtime_error("Idempotency key reused with different wallet operation");
        return previous[0]["balance_after"].as<long long>();
    }
    auto changed = tx.exec_params(
        "UPDATE flame_users SET coins=coins+$2,updated_at=NOW() WHERE id=$1 AND coins+$2>=0 RETURNING coins",
        user_id, delta);
    if (changed.empty()) throw std::runtime_error("Insufficient Flame Coins or unknown user");
    const auto balance = changed[0]["coins"].as<long long>();
    tx.exec_params(
        "INSERT INTO flame_wallet_transactions(user_id,delta,reason,idempotency_key,balance_after) VALUES($1,$2,$3,$4,$5)",
        user_id, delta, reason, idempotency_key, balance);
    return balance;
}

static std::string text_or_empty(const json& obj,const char* key) { return obj.contains(key)&&obj[key].is_string()?obj[key].get<std::string>():""; }
static void handle_support_message(const json& message, long long telegram_update_id) {
    const auto from=message.value("from",json::object());
    const auto chat=message.value("chat",json::object());
    if (!from.contains("id") || !chat.contains("id")) return;
    const auto user_id=from["id"].get<long long>();
    const auto message_text=message.contains("text")?message["text"].get<std::string>():"[Пользователь отправил не текстовое сообщение]";
    pqxx::connection conn(db_url()); pqxx::work tx(conn);
    auto user=tx.exec_params1("SELECT id,awaiting_support FROM flame_users WHERE telegram_id=$1 FOR UPDATE",user_id);
    if (!user["awaiting_support"].as<bool>()) { tx.commit(); return; }
    const auto internal_user_id=user["id"].as<long long>();
    tx.exec_params("SELECT pg_advisory_xact_lock($1)",internal_user_id);
    const auto recent=tx.exec_params1(
        "SELECT EXISTS(SELECT 1 FROM flame_support_tickets WHERE user_id=$1 AND created_at>NOW()-INTERVAL '60 seconds') AS recent",
        internal_user_id)["recent"].as<bool>();
    if(recent) {
        tx.exec_params("UPDATE flame_users SET awaiting_support=FALSE WHERE id=$1",internal_user_id);
        tx.commit();
        send_message(user_id,"⏳ Обращение уже недавно отправлено. Подожди минуту перед следующим сообщением в поддержку.");
        return;
    }
    auto ticket=tx.exec_params(
        "INSERT INTO flame_support_tickets(user_id,message,telegram_update_id) VALUES($1,$2,$3) "
        "ON CONFLICT (telegram_update_id) DO NOTHING RETURNING id",
        internal_user_id,message_text,telegram_update_id);
    if(ticket.empty()) {
        // Telegram retried an update after the ticket was already persisted.
        tx.exec_params("UPDATE flame_users SET awaiting_support=FALSE WHERE id=$1",internal_user_id);
        tx.commit();
        return;
    }
    const auto ticket_id=ticket[0]["id"].as<long long>();
    const auto admins=env("SUPPORT_ADMIN_IDS");
    std::stringstream ids(admins); std::string admin;
    const auto summary="📩 Обращение #"+std::to_string(ticket_id)+"\nОт: "+text_or_empty(from,"first_name")+" "+text_or_empty(from,"last_name")+"\nTelegram ID: "+std::to_string(user_id)+"\nUsername: "+(text_or_empty(from,"username").empty()?"не указан":"@"+text_or_empty(from,"username"))+"\n\n"+message_text+"\n\nОтвет: /reply "+std::to_string(ticket_id)+" текст\nЗакрыть: /close "+std::to_string(ticket_id);
    while(std::getline(ids,admin,',')) {
        try {
            std::size_t used=0; const auto aid=std::stoll(admin,&used);
            if(used!=admin.size() || aid<=0) continue;
            tx.exec_params("INSERT INTO flame_support_outbox(ticket_id,admin_telegram_id,message_text,source_chat_id,source_message_id) VALUES($1,$2,$3,$4,$5) ON CONFLICT(ticket_id,admin_telegram_id) DO NOTHING",
                ticket_id,aid,summary,chat["id"].get<long long>(),message.value("message_id",0LL));
        } catch(...) {}
    }
    tx.exec_params("UPDATE flame_users SET awaiting_support=FALSE WHERE id=$1",internal_user_id);
    tx.commit();
    send_message(user_id,admins.empty()?"✅ Обращение сохранено. Команда поддержки ещё не подключена.":"✅ Обращение сохранено и поставлено в очередь доставки поддержке.");
}
static long long support_outbox_retry_seconds() {
    const auto value=env("FLAME_SUPPORT_OUTBOX_RETRY_SECONDS","15");
    std::size_t used=0; const auto parsed=std::stoll(value,&used);
    if(used!=value.size() || parsed<1 || parsed>3600)
        throw std::runtime_error("FLAME_SUPPORT_OUTBOX_RETRY_SECONDS must be between 1 and 3600");
    return parsed;
}
static long long support_outbox_poll_seconds() {
    const auto value=env("FLAME_SUPPORT_OUTBOX_POLL_SECONDS","15");
    std::size_t used=0; const auto parsed=std::stoll(value,&used);
    if(used!=value.size() || parsed<1 || parsed>300)
        throw std::runtime_error("FLAME_SUPPORT_OUTBOX_POLL_SECONDS must be between 1 and 300");
    return parsed;
}
static void deliver_support_outbox() {
    if(env("FLAME_DISABLE_TELEGRAM_OUTBOUND")=="1") return;
    const auto retry_seconds=support_outbox_retry_seconds();
    try {
        pqxx::connection c(db_url()); pqxx::work tx(c);
        auto rows=tx.exec("SELECT id,admin_telegram_id,message_text,source_chat_id,source_message_id,(summary_sent_at IS NOT NULL) AS summary_sent FROM flame_support_outbox WHERE delivered_at IS NULL AND available_at<=NOW() AND (lease_until IS NULL OR lease_until<NOW()) ORDER BY id LIMIT 10 FOR UPDATE SKIP LOCKED");
        struct Job { long long id,admin,chat,message; std::string text; bool summary_sent; };
        std::vector<Job> jobs;
        for(const auto& row:rows) {
            Job job{row["id"].as<long long>(),row["admin_telegram_id"].as<long long>(),row["source_chat_id"].as<long long>(),row["source_message_id"].as<long long>(),row["message_text"].as<std::string>(),row["summary_sent"].as<bool>()};
            tx.exec_params("UPDATE flame_support_outbox SET attempts=attempts+1,lease_until=NOW()+INTERVAL '2 minutes' WHERE id=$1",job.id);
            jobs.push_back(std::move(job));
        }
        tx.commit();
        for(const auto& job:jobs) {
            bool ok=true; std::string error;
            if(!job.summary_sent) {
                auto sent=telegram_call("sendMessage",{{"chat_id",job.admin},{"text",job.text}});
                ok=sent.value("ok",false);
                error=sent.value("description",std::string{});
                if(ok) {
                    pqxx::connection db(db_url()); pqxx::work update(db);
                    update.exec_params("UPDATE flame_support_outbox SET summary_sent_at=COALESCE(summary_sent_at,NOW()) WHERE id=$1",job.id);
                    update.commit();
                }
            }
            if(ok && job.message>0) {
                auto copied=telegram_call("copyMessage",{{"chat_id",job.admin},{"from_chat_id",job.chat},{"message_id",job.message}});
                if(!copied.value("ok",false)) { ok=false; error=copied.value("description",std::string("copy failed")); }
            }
            pqxx::connection db(db_url()); pqxx::work update(db);
            if(ok) update.exec_params("UPDATE flame_support_outbox SET delivered_at=NOW(),lease_until=NULL,last_error=NULL WHERE id=$1",job.id);
            else update.exec_params("UPDATE flame_support_outbox SET lease_until=NULL,last_error=$2,available_at=NOW()+LEAST(INTERVAL '1 hour',INTERVAL '1 second'*$3::double precision*POWER(2,LEAST(attempts-1,8))) WHERE id=$1",job.id,error,retry_seconds);
            update.commit();
        }
    } catch(const std::exception& e) { std::cerr<<"Support outbox error: "<<e.what()<<std::endl; }
    try {
        pqxx::connection c(db_url()); pqxx::work tx(c);
        auto rows=tx.exec("SELECT id,recipient_telegram_id,message_text FROM flame_support_user_outbox WHERE delivered_at IS NULL AND available_at<=NOW() AND (lease_until IS NULL OR lease_until<NOW()) ORDER BY id LIMIT 10 FOR UPDATE SKIP LOCKED");
        struct UserJob { long long id,recipient; std::string text; };
        std::vector<UserJob> jobs;
        for(const auto& row:rows) {
            jobs.push_back({row["id"].as<long long>(),row["recipient_telegram_id"].as<long long>(),row["message_text"].as<std::string>()});
            tx.exec_params("UPDATE flame_support_user_outbox SET attempts=attempts+1,lease_until=NOW()+INTERVAL '2 minutes' WHERE id=$1",row["id"].as<long long>());
        }
        tx.commit();
        for(const auto& job:jobs) {
            const auto sent=telegram_call("sendMessage",{{"chat_id",job.recipient},{"text",job.text}});
            pqxx::connection db(db_url()); pqxx::work update(db);
            if(sent.value("ok",false))
                update.exec_params("UPDATE flame_support_user_outbox SET delivered_at=NOW(),lease_until=NULL,last_error=NULL WHERE id=$1",job.id);
            else
                update.exec_params("UPDATE flame_support_user_outbox SET lease_until=NULL,last_error=$2,available_at=NOW()+LEAST(INTERVAL '1 hour',INTERVAL '1 second'*$3::double precision*POWER(2,LEAST(attempts-1,8))) WHERE id=$1",job.id,sent.value("description",std::string("Telegram delivery failed")),retry_seconds);
            update.commit();
        }
    } catch(const std::exception& e) { std::cerr<<"Support user outbox error: "<<e.what()<<std::endl; }
}

static bool configured_support_admin(long long id) {
    std::stringstream stream(env("SUPPORT_ADMIN_IDS")); std::string item;
    while(std::getline(stream,item,',')) { try { if(std::stoll(item)==id) return true; } catch(...) {} }
    return false;
}
static void handle_support_admin_command(long long admin_id,const std::string& command) {
    std::istringstream input(command); std::string action; long long ticket_id=0;
    input>>action>>ticket_id;
    if(ticket_id<=0) { send_message(admin_id,"Формат: /reply НОМЕР текст или /close НОМЕР"); return; }
    try {
        pqxx::connection c(db_url()); pqxx::work tx(c);
        auto ticket=tx.exec_params("SELECT u.telegram_id FROM flame_support_tickets t JOIN flame_users u ON u.id=t.user_id WHERE t.id=$1 AND t.status='OPEN' FOR UPDATE OF t",ticket_id);
        if(ticket.empty()) { tx.commit(); send_message(admin_id,"Открытое обращение не найдено."); return; }
        const auto user_id=ticket[0]["telegram_id"].as<long long>();
        if(action=="/close") {
            tx.exec_params("UPDATE flame_support_tickets SET status='CLOSED',closed_at=NOW() WHERE id=$1",ticket_id);
            tx.exec_params("INSERT INTO flame_support_user_outbox(ticket_id,recipient_telegram_id,message_text) VALUES($1,$2,$3)",
                ticket_id,user_id,"Ваше обращение #"+std::to_string(ticket_id)+" закрыто поддержкой.");
            tx.commit(); send_message(admin_id,"Обращение #"+std::to_string(ticket_id)+" закрыто."); return;
        }
        if(action!="/reply") { tx.commit(); return; }
        std::string reply; std::getline(input,reply);
        const auto first=reply.find_first_not_of(" ");
        if(first==std::string::npos) { tx.commit(); send_message(admin_id,"Добавь текст: /reply НОМЕР текст"); return; }
        reply.erase(0,first);
        tx.exec_params("INSERT INTO flame_support_ticket_messages(ticket_id,author_telegram_id,body) VALUES($1,$2,$3)",ticket_id,admin_id,reply);
        tx.exec_params("INSERT INTO flame_support_user_outbox(ticket_id,recipient_telegram_id,message_text) VALUES($1,$2,$3)",
            ticket_id,user_id,"Ответ поддержки по обращению #"+std::to_string(ticket_id)+":\n\n"+reply);
        tx.commit();
        send_message(admin_id,env("FLAME_DISABLE_TELEGRAM_OUTBOUND")=="1"?"Ответ сохранён (доставка отключена в тестовом режиме).":"Ответ сохранён и поставлен в очередь доставки пользователю.");
    } catch(const std::exception& e) { std::cerr<<"Support command error: "<<e.what()<<std::endl; send_message(admin_id,"Не удалось обработать команду поддержки."); }
}

static void handle_group_message(const json& message) {
    const auto from=message.value("from",json::object()); const auto chat=message.value("chat",json::object());
    if (!from.contains("id") || !chat.contains("id") || from.value("is_bot",false)) return;
    const auto kind=chat.value("type",std::string{});
    if (kind!="group" && kind!="supergroup") return;
    const auto txt=text_or_empty(message,"text"); if (!txt.empty() && txt[0]=='/') return;
    const auto chat_id=chat["id"].get<long long>(), user_id=from["id"].get<long long>();
    pqxx::connection conn(db_url()); pqxx::work tx(conn);
    auto c=tx.exec_params("SELECT id,timezone FROM flame_chats WHERE telegram_id=$1",chat_id);
    auto u=tx.exec_params("SELECT id FROM flame_users WHERE telegram_id=$1",user_id);
    if(c.empty()||u.empty()) { tx.commit(); return; }
    const auto cid=c[0]["id"].as<long long>(), uid=u[0]["id"].as<long long>();
    tx.exec_params("SELECT pg_advisory_xact_lock($1)",cid);
    auto day=tx.exec_params1("SELECT (NOW() AT TIME ZONE $1)::date::text AS day",c[0]["timezone"].as<std::string>())["day"].as<std::string>();
    auto m=tx.exec_params("SELECT eligible,eligible_from_day::text AS eligible_from_day FROM flame_members WHERE chat_id=$1 AND user_id=$2",cid,uid);
    if(m.empty()||!m[0]["eligible"].as<bool>()) { tx.commit(); return; }
    // Joining today activates participation tomorrow in the chat's local timezone.
    if(m[0]["eligible_from_day"].as<std::string>() > day) { tx.commit(); return; }
    tx.exec_params("INSERT INTO flame_daily_activity(chat_id,user_id,day_key) VALUES($1,$2,$3::date) ON CONFLICT DO NOTHING",cid,uid,day);
    auto eligible=tx.exec_params1("SELECT COUNT(*) AS n FROM flame_members WHERE chat_id=$1 AND eligible=TRUE AND eligible_from_day<=$2::date",cid,day)["n"].as<int>();
    auto active=tx.exec_params1("SELECT COUNT(*) AS n FROM flame_daily_activity a JOIN flame_members m ON m.chat_id=a.chat_id AND m.user_id=a.user_id AND m.eligible=TRUE AND m.eligible_from_day<=$2::date WHERE a.chat_id=$1 AND a.day_key=$2::date",cid,day)["n"].as<int>();
    if(eligible<2||active<eligible) { tx.commit(); return; }
    tx.exec_params("INSERT INTO flame_streaks(chat_id) VALUES($1) ON CONFLICT DO NOTHING",cid);
    auto streak=tx.exec_params1("SELECT current_days,best_days,status,broken_at,last_day_key::text AS last_day_key FROM flame_streaks WHERE chat_id=$1 FOR UPDATE",cid);
    if(!streak["last_day_key"].is_null() && streak["last_day_key"].as<std::string>()==day) { tx.commit(); return; }
    auto prev=tx.exec_params1("SELECT ($1::date - INTERVAL '1 day')::date::text AS d",day)["d"].as<std::string>();
    if(!streak["last_day_key"].is_null() && streak["last_day_key"].as<std::string>()<prev) {
        if(streak["status"].as<std::string>()=="ACTIVE" && optional_positive_env("FLAME_RESTORE_COINS_PER_DAY")>0) {
            tx.exec_params("UPDATE flame_streaks SET status='BROKEN',broken_days=GREATEST(current_days,broken_days),broken_at=COALESCE(broken_at,NOW()),current_days=0 WHERE chat_id=$1",cid);
            tx.commit();
            send_message(chat_id,"🔥 Огонёк прервался. Его можно восстановить в течение установленного времени.");
            return;
        }
        if(streak["status"].as<std::string>()=="BROKEN") {
            const auto open=tx.exec_params1("SELECT broken_at IS NOT NULL AND NOW() <= broken_at + ($1::double precision * INTERVAL '1 hour') AS is_open FROM flame_streaks WHERE chat_id=$2",restore_window_hours(),cid)["is_open"].as<bool>();
            if(open) { tx.commit(); return; }
        }
    }
    auto next=1;
    if(!streak["last_day_key"].is_null() && streak["last_day_key"].as<std::string>()==prev && streak["status"].as<std::string>()=="ACTIVE")
        next=streak["current_days"].as<int>()+1;
    const auto best=std::max(next,streak["best_days"].as<int>());
    tx.exec_params("UPDATE flame_streaks SET current_days=$1,best_days=$2,last_day_key=$3::date,status='ACTIVE',broken_days=0,broken_at=NULL WHERE chat_id=$4",next,best,day,cid);
    const auto daily_reward=optional_positive_env("FLAME_DAILY_REWARD_COINS");
    if(daily_reward>0) {
        const auto rewarded=tx.exec_params("SELECT m.user_id FROM flame_members m JOIN flame_daily_activity a ON a.chat_id=m.chat_id AND a.user_id=m.user_id AND a.day_key=$2::date WHERE m.chat_id=$1 AND m.eligible=TRUE AND m.eligible_from_day<=$2::date ORDER BY m.user_id",cid,day);
        for(const auto& member:rewarded) {
            const auto reward_user=member["user_id"].as<long long>();
            const auto reward_key="daily-group-reward:"+std::to_string(cid)+":"+day+":"+std::to_string(reward_user);
            wallet_adjust(tx,reward_user,daily_reward,"group_daily_streak_reward",reward_key);
        }
    }
    tx.commit();
    send_message(chat_id,"🔥 Огонёк группы: "+std::to_string(next)+" дн. Все участники отметились сегодня!");
}
static void process_update_body(const json& update) {
    if(update.contains("callback_query")) {
        const auto cb=update["callback_query"]; const auto data=cb.value("data",std::string{});
        const auto from=cb.value("from",json::object()); const auto user_id=from.value("id",0LL);
        if(data=="support:start" && user_id) {
            pqxx::connection c(db_url()); pqxx::work t(c); upsert_user(t,from);
            t.exec_params("UPDATE flame_users SET awaiting_support=TRUE WHERE telegram_id=$1",user_id); t.commit();
            telegram_call("answerCallbackQuery",{{"callback_query_id",cb.value("id",std::string{})}});
            send_message(user_id,"Напиши следующим сообщением, чем мы можем помочь. Оно будет отправлено команде поддержки.");
        }
        return;
    }
    if(!update.contains("message")) return;
    const auto message=update["message"]; const auto from=message.value("from",json::object());
    if(!from.contains("id") || from.value("is_bot",false)) return;
    const auto chat=message.value("chat",json::object()); const auto chat_id=chat.value("id",0LL);
    const auto type=chat.value("type",std::string{});
    const auto txt=text_or_empty(message,"text");
    if(type=="private") {
        const auto private_user_id=from["id"].get<long long>();
        if(configured_support_admin(private_user_id) && (txt.rfind("/reply",0)==0 || txt.rfind("/close",0)==0)) { handle_support_admin_command(private_user_id,txt); return; }
        pqxx::connection c(db_url()); pqxx::work t(c); upsert_user(t,from);
        auto u=t.exec_params1("SELECT awaiting_support FROM flame_users WHERE telegram_id=$1",from["id"].get<long long>());
        t.commit();
        if(txt=="/start") {
            send_message(chat_id,"🔥 Привет, "+text_or_empty(from,"first_name")+"! Это Flame — бот, который помогает поддерживать огоньки активности с друзьями. Общайтесь каждый день, сохраняйте серию и открывайте достижения. Приглашай друзей и следи, чтобы ваш огонёк не погас!",main_keyboard());
        } else if(txt=="/cancel" && u["awaiting_support"].as<bool>()) {
            pqxx::connection cc(db_url()); pqxx::work ct(cc);
            ct.exec_params("UPDATE flame_users SET awaiting_support=FALSE WHERE telegram_id=$1",from["id"].get<long long>());
            ct.commit();
            send_message(chat_id,"Обращение отменено. Если понадобится помощь, нажми «Поддержка» ещё раз.");
        } else if(txt=="/help") {
            send_message(chat_id,"Flame помогает поддерживать серии активности с друзьями. Нажми кнопку «Поддержка», если нужна помощь.",main_keyboard());
        } else if(u["awaiting_support"].as<bool>()) handle_support_message(message, update.value("update_id",0LL));
        else if(!txt.empty() && txt[0]!='/') send_message(chat_id,"Привет! Нажми /start, чтобы открыть меню Flame.");
        return;
    }
    if(type=="group" || type=="supergroup") {
        if(txt=="/join" || txt.rfind("/join@",0)==0) {
            pqxx::connection c(db_url()); pqxx::work t(c); upsert_user(t,from);
            auto configured_timezone=env("DEFAULT_TIMEZONE","Europe/Berlin");
            if(t.exec_params("SELECT 1 FROM pg_timezone_names WHERE name=$1",configured_timezone).empty()) configured_timezone="Europe/Berlin";
            t.exec_params("INSERT INTO flame_chats(telegram_id,kind,title,timezone) VALUES($1,$2,$3,$4) ON CONFLICT(telegram_id) DO UPDATE SET title=EXCLUDED.title",chat_id,type,text_or_empty(chat,"title"),configured_timezone);
            auto cid=t.exec_params1("SELECT id FROM flame_chats WHERE telegram_id=$1",chat_id)["id"].as<long long>();
            t.exec_params("SELECT pg_advisory_xact_lock($1)",cid);
            auto uid=t.exec_params1("SELECT id FROM flame_users WHERE telegram_id=$1",from["id"].get<long long>())["id"].as<long long>();
            auto chat_timezone=t.exec_params1("SELECT timezone FROM flame_chats WHERE id=$1",cid)["timezone"].as<std::string>();
            auto activation_day=t.exec_params1("SELECT ((NOW() AT TIME ZONE $1)::date + 1)::text AS day",chat_timezone)["day"].as<std::string>();
            t.exec_params("INSERT INTO flame_members(chat_id,user_id,eligible,eligible_from_day) VALUES($1,$2,TRUE,$3::date) ON CONFLICT(chat_id,user_id) DO UPDATE SET eligible=TRUE,eligible_from_day=CASE WHEN flame_members.eligible THEN flame_members.eligible_from_day ELSE EXCLUDED.eligible_from_day END",cid,uid,activation_day); t.commit();
            send_message(chat_id,"🔥 Ты присоединился к огоньку! Ты уже в списке участников, а засчитываться для ежедневного огонька начнёшь с завтрашнего дня."); return;
        }
        if(txt=="/leave" || txt.rfind("/leave@",0)==0) {
            pqxx::connection c(db_url()); pqxx::work t(c); auto chat_row=t.exec_params("SELECT id FROM flame_chats WHERE telegram_id=$1",chat_id); if(chat_row.empty()) { t.commit(); send_message(chat_id,"В этой группе ещё нет активного огонька. Напиши /join, чтобы присоединиться."); return; } t.exec_params("SELECT pg_advisory_xact_lock($1)",chat_row[0]["id"].as<long long>()); t.exec_params("UPDATE flame_members m SET eligible=FALSE FROM flame_chats ch,flame_users u WHERE m.chat_id=ch.id AND m.user_id=u.id AND ch.telegram_id=$1 AND u.telegram_id=$2",chat_id,from["id"].get<long long>()); t.commit();
            send_message(chat_id,"Ты вышел из огонька. Твои сообщения больше не учитываются."); return;
        }
        if(txt=="/status" || txt.rfind("/status@",0)==0) {
            pqxx::connection c(db_url()); pqxx::read_transaction t(c);
            auto rows=t.exec_params("SELECT COALESCE(s.current_days,0) AS days,(SELECT COUNT(*) FROM flame_members m WHERE m.chat_id=ch.id AND m.eligible=TRUE) AS members FROM flame_chats ch LEFT JOIN flame_streaks s ON s.chat_id=ch.id WHERE ch.telegram_id=$1",chat_id);
            send_message(chat_id,rows.empty()?"В этой группе огонёк ещё не создан. Напиши /join, чтобы начать.":"🔥 Огонёк: "+rows[0]["days"].as<std::string>()+" дн.\nУчастников: "+rows[0]["members"].as<std::string>()); return;
        }
        handle_group_message(message);
    }
}

static void process_update(const json& update) {
    const auto update_id=update.value("update_id",0LL);
    pqxx::connection conn(db_url());
    pqxx::work tx(conn);
    // Keep the update locked until its side effects finish. A crash before commit
    // leaves no dedupe row, so Telegram can safely retry the webhook.
    tx.exec_params("SELECT pg_advisory_xact_lock($1)",update_id);
    const auto seen=tx.exec_params("SELECT 1 FROM flame_telegram_updates WHERE update_id=$1",update_id);
    if(!seen.empty()) { tx.commit(); return; }
    process_update_body(update);
    tx.exec_params("INSERT INTO flame_telegram_updates(update_id) VALUES($1)",update_id);
    tx.commit();
}

static void expire_streaks() {
    try {
        std::vector<long long> candidates;
        {
            pqxx::connection c(db_url()); pqxx::read_transaction tx(c);
            const auto rows=tx.exec("SELECT s.chat_id FROM flame_streaks s JOIN flame_chats ch ON ch.id=s.chat_id WHERE s.status='ACTIVE' AND s.last_day_key < ((NOW() AT TIME ZONE ch.timezone)::date - 1)");
            for(const auto& row:rows) candidates.push_back(row["chat_id"].as<long long>());
        }
        for(const auto chat_id:candidates) {
            pqxx::connection c(db_url()); pqxx::work tx(c);
            tx.exec_params("SELECT pg_advisory_xact_lock($1)",chat_id);
            tx.exec_params("UPDATE flame_streaks s SET status='BROKEN',broken_days=GREATEST(s.current_days,s.broken_days),broken_at=COALESCE(s.broken_at,NOW()),current_days=0 FROM flame_chats ch WHERE ch.id=s.chat_id AND s.chat_id=$1 AND s.last_day_key < ((NOW() AT TIME ZONE ch.timezone)::date - 1) AND s.status='ACTIVE'",chat_id);
            tx.commit();
        }
        pqxx::connection c(db_url()); pqxx::work tx(c);
        tx.exec("DELETE FROM flame_telegram_updates WHERE received_at < NOW() - INTERVAL '7 days'");
        tx.commit();
    } catch(const std::exception& e) { std::cerr << "Expiry worker error: " << e.what() << std::endl; }
}
static std::string url_origin(const std::string& url) {
    const auto scheme=url.find("://");
    if(scheme==std::string::npos) return {};
    const auto end=url.find('/',scheme+3);
    return url.substr(0,end);
}
static http::response<http::string_body> response(http::status status,const std::string& body,const std::string& type="application/json") {
    http::response<http::string_body> res{status,11}; res.set(http::field::content_type,type); res.set(http::field::access_control_allow_headers,"authorization,content-type"); res.set(http::field::access_control_allow_methods,"GET,POST,OPTIONS");
    res.set(http::field::cache_control,"no-store");
    res.set("X-Content-Type-Options","nosniff");
    res.set("Referrer-Policy","no-referrer");
    res.set("X-Frame-Options","DENY");
    res.set("Content-Security-Policy","default-src 'none'; style-src 'unsafe-inline'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'");
    res.body()=body; res.prepare_payload(); return res;
}
static http::response<http::string_body> route(const http::request<http::string_body>& req) {
    const std::string target(req.target()); const auto q=target.find('?'); const auto path=target.substr(0,q);
    if(req.method()==http::verb::options) return response(http::status::no_content,"");
    if(path=="/" || path=="/app" || path=="/app/") {
        std::ifstream file("web/index.html");
        if(!file) return response(http::status::not_found,R"({"error":"miniapp_not_found"})");
        std::stringstream page; page << file.rdbuf();
        auto res=response(http::status::ok,page.str(),"text/html; charset=utf-8");
        res.set("Content-Security-Policy","default-src 'self'; script-src 'self' 'unsafe-inline' https://telegram.org; style-src 'self' 'unsafe-inline'; img-src 'self' data: https:; connect-src 'self'; base-uri 'none'; form-action 'none'; frame-ancestors https://web.telegram.org https://*.telegram.org");
        return res;
    }
    if(path=="/health") return response(http::status::ok,R"({"ok":true,"service":"flame-cpp"})");
    if(path=="/ready") { try { pqxx::connection c(db_url()); pqxx::nontransaction tx(c); tx.exec("SELECT 1"); return response(http::status::ok,R"({"ok":true,"database":"connected"})"); } catch(...) { return response(http::status::service_unavailable,R"({"ok":false})"); } }
    if(path=="/legal/terms") return response(http::status::ok,html_page("Правила Flame","<h1>Правила проекта Flame</h1><p>Flame помогает создавать серии активности между участниками Telegram-чатов.</p><h2>Использование</h2><p>Не отправляйте спам и не пытайтесь нарушать работу сервиса. Уважайте других участников.</p><h2>Профиль</h2><p>Профиль Flame связан с вашим Telegram ID.</p><p><strong>Черновик:</strong> владелец проекта должен добавить контакты, возрастные условия и применимые юридические сведения до запуска.</p>"),"text/html; charset=utf-8");
    if(path=="/legal/privacy") return response(http::status::ok,html_page("Конфиденциальность Flame","<h1>Политика конфиденциальности Flame</h1><p>Обрабатываются Telegram ID, имя, фамилия и username (если доступны), сведения об участии в огоньках, ежедневная активность и обращения в поддержку.</p><p>Данные нужны для входа через Telegram, отображения профиля, подсчёта серий и обработки поддержки.</p><p>Данные хранятся в базе проекта и передаются Telegram при отправке сообщений ботом.</p><p><strong>Черновик:</strong> до запуска нужно указать оператора данных, сроки хранения, порядок удаления, хостинг и обработчиков.</p>"),"text/html; charset=utf-8");
    if(path=="/telegram/webhook" && req.method()==http::verb::post) {
        const auto secret_view=req["X-Telegram-Bot-Api-Secret-Token"]; const std::string supplied_secret(secret_view.data(),secret_view.size());
        const auto expected_secret=env("TELEGRAM_WEBHOOK_SECRET");
        if(expected_secret.empty() || supplied_secret.size()!=expected_secret.size() || CRYPTO_memcmp(supplied_secret.data(),expected_secret.data(),expected_secret.size())!=0) return response(http::status::unauthorized,R"({"error":"unauthorized"})");
        try { auto update=json::parse(req.body()); process_update(update); return response(http::status::ok,R"({"ok":true})"); }
        catch(const std::exception& e) {
            std::cerr<<"Update error: "<<e.what()<<std::endl;
            try {
                auto failed=json::parse(req.body());
                if(failed.contains("update_id")) {
                    pqxx::connection db(db_url()); pqxx::work cleanup(db);
                    cleanup.exec_params("DELETE FROM flame_telegram_updates WHERE update_id=$1",failed["update_id"].get<long long>());
                    cleanup.commit();
                }
            } catch(...) {}
            return response(http::status::internal_server_error,R"({"error":"update_failed"})");
        }
    }

    if(path=="/api/groups" && req.method()==http::verb::get) {
        auto auth_view=req[http::field::authorization];
        std::string auth(auth_view.data(),auth_view.size());
        const std::string prefix="Bearer ";
        json tg;
        if(auth.rfind(prefix,0)!=0 || !verify_init_data(auth.substr(prefix.size()),env("BOT_TOKEN"),tg))
            return response(http::status::unauthorized,R"({"error":"unauthorized"})");
        try {
            pqxx::connection c(db_url());
            pqxx::read_transaction tx(c);
            const auto rows=tx.exec_params(
                "SELECT ch.telegram_id::text AS telegram_id,COALESCE(ch.title,'') AS title,ch.kind,ch.timezone,"
                "COALESCE(st.current_days,0) AS current_days,COALESCE(st.best_days,0) AS best_days,COALESCE(st.broken_days,0) AS broken_days,"
                "COALESCE(st.status,'ACTIVE') AS streak_status,"
                "(SELECT COUNT(*) FROM flame_members pm WHERE pm.chat_id=ch.id AND pm.eligible=TRUE) AS participant_count,"
                "(SELECT COUNT(*) FROM flame_members em WHERE em.chat_id=ch.id AND em.eligible=TRUE "
                "AND em.eligible_from_day<=(NOW() AT TIME ZONE ch.timezone)::date) AS required_today_count,"
                "(SELECT COUNT(*) FROM flame_daily_activity a JOIN flame_members em "
                "ON em.chat_id=a.chat_id AND em.user_id=a.user_id AND em.eligible=TRUE "
                "AND em.eligible_from_day<=a.day_key "
                "WHERE a.chat_id=ch.id AND a.day_key=(NOW() AT TIME ZONE ch.timezone)::date) AS active_today_count "
                "FROM flame_members mine JOIN flame_chats ch ON ch.id=mine.chat_id "
                "LEFT JOIN flame_streaks st ON st.chat_id=ch.id "
                "WHERE mine.user_id=(SELECT id FROM flame_users WHERE telegram_id=$1) AND mine.eligible=TRUE "
                "ORDER BY ch.created_at DESC",
                tg["id"].get<long long>());
            json groups=json::array();
            for(const auto& row:rows) {
                const auto required=row["required_today_count"].as<long long>();
                const auto active=row["active_today_count"].as<long long>();
                groups.push_back({
                    {"telegramId",row["telegram_id"].as<std::string>()},
                    {"title",row["title"].as<std::string>()},
                    {"type",row["kind"].as<std::string>()},
                    {"timezone",row["timezone"].as<std::string>()},
                    {"currentDays",row["current_days"].as<int>()},
                    {"bestDays",row["best_days"].as<int>()},
                    {"flameCount",row["current_days"].as<int>()},
                    {"currentDuration",duration_label(row["current_days"].as<int>())},
                    {"bestDuration",duration_label(row["best_days"].as<int>())},
                    {"restoreDays",row["broken_days"].as<int>()},
                    {"restoreFlameCount",row["broken_days"].as<int>()},
                    {"restoreDuration",duration_label(row["broken_days"].as<int>())},
                    {"restoreCost",row["broken_days"].as<int>()>0 && optional_positive_env("FLAME_RESTORE_COINS_PER_DAY")<=std::numeric_limits<long long>::max()/row["broken_days"].as<int>() ? row["broken_days"].as<int>()*optional_positive_env("FLAME_RESTORE_COINS_PER_DAY") : 0},
                    {"streakStatus",row["streak_status"].as<std::string>()},
                    {"participantCount",row["participant_count"].as<long long>()},
                    {"requiredTodayCount",required},
                    {"activeTodayCount",active},
                    {"todayComplete",required>=2 && active>=required}
                });
            }
            return response(http::status::ok,json{{"groups",groups}}.dump());
        } catch(const std::exception& e) {
            std::cerr<<"Groups API error: "<<e.what()<<std::endl;
            return response(http::status::internal_server_error,R"({"error":"groups_error"})");
        }
    }

    if(path.rfind("/api/groups/",0)==0 && path.size()>std::string("/api/groups/").size()+std::string("/members").size()
       && path.substr(path.size()-std::string("/members").size())=="/members"
       && req.method()==http::verb::get) {
        auto auth_view=req[http::field::authorization];
        std::string auth(auth_view.data(),auth_view.size());
        const std::string prefix="Bearer ";
        json tg;
        if(auth.rfind(prefix,0)!=0 || !verify_init_data(auth.substr(prefix.size()),env("BOT_TOKEN"),tg))
            return response(http::status::unauthorized,R"({"error":"unauthorized"})");
        try {
            const auto id=path.substr(std::string("/api/groups/").size(),
                path.size()-std::string("/api/groups/").size()-std::string("/members").size());
            long long group_telegram_id=0;
            const auto parsed_id=std::from_chars(id.data(),id.data()+id.size(),group_telegram_id);
            if(id.empty() || parsed_id.ec!=std::errc{} || parsed_id.ptr!=id.data()+id.size())
                return response(http::status::bad_request,R"({"error":"invalid_group_id"})");
            pqxx::connection c(db_url());
            pqxx::read_transaction tx(c);
            const auto rows=tx.exec_params(
                "SELECT u.telegram_id::text,u.username,u.first_name,u.last_name,"
                "m.eligible_from_day::text AS eligible_from_day,"
                "(SELECT COUNT(DISTINCT a.day_key) FROM flame_daily_activity a WHERE a.chat_id=ch.id AND a.user_id=u.id) AS active_days,"
                "EXISTS(SELECT 1 FROM flame_daily_activity a WHERE a.chat_id=ch.id AND a.user_id=u.id "
                "AND a.day_key=(NOW() AT TIME ZONE ch.timezone)::date "
                "AND m.eligible_from_day<=(NOW() AT TIME ZONE ch.timezone)::date) AS active_today "
                "FROM flame_chats ch "
                "JOIN flame_members requester ON requester.chat_id=ch.id AND requester.eligible=TRUE "
                "AND requester.user_id=(SELECT id FROM flame_users WHERE telegram_id=$2) "
                "JOIN flame_members m ON m.chat_id=ch.id AND m.eligible=TRUE "
                "JOIN flame_users u ON u.id=m.user_id "
                "WHERE ch.telegram_id=$1 ORDER BY u.first_name,u.last_name NULLS FIRST",
                group_telegram_id,tg["id"].get<long long>());
            if(rows.empty()) {
                const auto exists=tx.exec_params("SELECT 1 FROM flame_chats WHERE telegram_id=$1",group_telegram_id);
                if(exists.empty()) return response(http::status::not_found,R"({"error":"group_not_found"})");
                return response(http::status::forbidden,R"({"error":"not_a_group_member"})");
            }
            json members=json::array();
            for(const auto& row:rows) {
                const auto telegram_id=row["telegram_id"].as<std::string>();
                json member={
                    {"telegramId",telegram_id},
                    {"firstName",row["first_name"].as<std::string>()},
                    {"eligibleFromDay",row["eligible_from_day"].as<std::string>()},
                    {"activeToday",row["active_today"].as<bool>()},
                    {"activeDays",row["active_days"].as<long long>()},
                    {"telegramUrl",row["username"].is_null()?"tg://user?id="+telegram_id:"https://t.me/"+row["username"].as<std::string>()}
                };
                if(!row["username"].is_null()) member["username"]=row["username"].as<std::string>();
                if(!row["last_name"].is_null()) member["lastName"]=row["last_name"].as<std::string>();
                members.push_back(std::move(member));
            }
            return response(http::status::ok,json{{"members",members}}.dump());
        } catch(const std::exception& e) {
            std::cerr<<"Group members API error: "<<e.what()<<std::endl;
            return response(http::status::internal_server_error,R"({"error":"group_members_error"})");
        }
    }

    if(path.rfind("/api/groups/",0)==0 &&
       path.size()>std::string("/api/groups/").size()+std::string("/restore/quote").size() &&
       path.substr(path.size()-std::string("/restore/quote").size())=="/restore/quote" &&
       req.method()==http::verb::get) {
        auto auth_view=req[http::field::authorization];
        std::string auth(auth_view.data(),auth_view.size());
        const std::string prefix="Bearer "; json tg;
        if(auth.rfind(prefix,0)!=0 || !verify_init_data(auth.substr(prefix.size()),env("BOT_TOKEN"),tg))
            return response(http::status::unauthorized,R"({"error":"unauthorized"})");
        long long rate=0, window_hours=24, group_telegram_id=0;
        try {
            rate=optional_positive_env("FLAME_RESTORE_COINS_PER_DAY");
            if(rate<=0) return response(http::status::service_unavailable,R"({"error":"restore_not_configured"})");
            window_hours=restore_window_hours();
        } catch(...) { return response(http::status::service_unavailable,R"({"error":"restore_not_configured"})"); }
        const auto suffix=std::string("/restore/quote");
        const auto id=path.substr(std::string("/api/groups/").size(),path.size()-std::string("/api/groups/").size()-suffix.size());
        const auto parsed=std::from_chars(id.data(),id.data()+id.size(),group_telegram_id);
        if(id.empty() || parsed.ec!=std::errc{} || parsed.ptr!=id.data()+id.size())
            return response(http::status::bad_request,R"({"error":"invalid_group_id"})");
        try {
            pqxx::connection c(db_url()); pqxx::work tx(c);
            const auto chat=tx.exec_params("SELECT id FROM flame_chats WHERE telegram_id=$1",group_telegram_id);
            if(chat.empty()) return response(http::status::not_found,R"({"error":"group_not_found"})");
            const auto chat_id=chat[0]["id"].as<long long>();
            tx.exec_params("SELECT pg_advisory_xact_lock($1)",chat_id);
            const auto member=tx.exec_params("SELECT u.id,u.coins FROM flame_users u JOIN flame_members m ON m.user_id=u.id JOIN flame_chats ch ON ch.id=m.chat_id WHERE u.telegram_id=$1 AND m.chat_id=$2 AND m.eligible=TRUE AND m.eligible_from_day<=(NOW() AT TIME ZONE ch.timezone)::date",tg["id"].get<long long>(),chat_id);
            if(member.empty()) return response(http::status::forbidden,R"({"error":"not_a_group_member"})");
            const auto streak=tx.exec_params("SELECT broken_days,status,broken_at FROM flame_streaks WHERE chat_id=$1 FOR UPDATE",chat_id);
            if(streak.empty() || streak[0]["status"].as<std::string>()!="BROKEN" || streak[0]["broken_at"].is_null() || streak[0]["broken_days"].as<int>()<=0)
                return response(http::status::conflict,R"({"error":"streak_not_restorable"})");
            const auto valid=tx.exec_params1("SELECT NOW() <= $1::timestamptz + ($2::bigint * INTERVAL '1 hour') AS valid",streak[0]["broken_at"].as<std::string>(),window_hours)["valid"].as<bool>();
            if(!valid) return response(http::status::conflict,R"({"error":"restore_window_expired"})");
            const auto days=streak[0]["broken_days"].as<int>();
            if(rate>std::numeric_limits<long long>::max()/days)
                return response(http::status::service_unavailable,R"({"error":"restore_not_configured"})");
            const auto cost=rate*days;
            const auto balance=member[0]["coins"].as<long long>();
            tx.commit();
            return response(http::status::ok,json{
                {"restoredDays",days},{"duration",duration_label(days)},
                {"coinsPerDay",rate},{"coinsRequired",cost},{"balance",balance},
                {"canAfford",balance>=cost},{"requiresConfirmation",true}
            }.dump());
        } catch(const std::exception& e) {
            std::cerr<<"Streak restore quote error: "<<e.what()<<std::endl;
            return response(http::status::internal_server_error,R"({"error":"restore_quote_error"})");
        }
    }

    if(path.rfind("/api/groups/",0)==0 &&
       path.size()>std::string("/api/groups/").size()+std::string("/restore").size() &&
       path.substr(path.size()-std::string("/restore").size())=="/restore" &&
       req.method()==http::verb::post) {
        auto auth_view=req[http::field::authorization];
        std::string auth(auth_view.data(),auth_view.size());
        const std::string prefix="Bearer "; json tg;
        if(auth.rfind(prefix,0)!=0 || !verify_init_data(auth.substr(prefix.size()),env("BOT_TOKEN"),tg))
            return response(http::status::unauthorized,R"({"error":"unauthorized"})");
        long long cost=0, window_hours=24;
        try {
            const auto rate=optional_positive_env("FLAME_RESTORE_COINS_PER_DAY");
            if(rate<=0) return response(http::status::service_unavailable,R"({"error":"restore_not_configured"})");
            window_hours=restore_window_hours();
        } catch(...) { return response(http::status::service_unavailable,R"({"error":"restore_not_configured"})"); }
        const auto suffix=std::string("/restore");
        const auto id=path.substr(std::string("/api/groups/").size(),path.size()-std::string("/api/groups/").size()-suffix.size());
        long long group_telegram_id=0;
        const auto parsed=std::from_chars(id.data(),id.data()+id.size(),group_telegram_id);
        if(id.empty() || parsed.ec!=std::errc{} || parsed.ptr!=id.data()+id.size())
            return response(http::status::bad_request,R"({"error":"invalid_group_id"})");
        json confirmation;
        try { confirmation=json::parse(req.body()); }
        catch(...) { return response(http::status::bad_request,R"({"error":"confirmation_required"})"); }
        if(!confirmation.is_object() || !confirmation.value("confirm",false) ||
           !confirmation.contains("expectedDays") || !confirmation["expectedDays"].is_number_integer() ||
           !confirmation.contains("expectedCost") || !confirmation["expectedCost"].is_number_integer())
            return response(http::status::bad_request,R"({"error":"confirmation_required"})");
        try {
            pqxx::connection c(db_url()); pqxx::work tx(c);
            const auto chat=tx.exec_params("SELECT id FROM flame_chats WHERE telegram_id=$1",group_telegram_id);
            if(chat.empty()) return response(http::status::not_found,R"({"error":"group_not_found"})");
            const auto chat_id=chat[0]["id"].as<long long>();
            tx.exec_params("SELECT pg_advisory_xact_lock($1)",chat_id);
            const auto member=tx.exec_params("SELECT u.id FROM flame_users u JOIN flame_members m ON m.user_id=u.id JOIN flame_chats ch ON ch.id=m.chat_id WHERE u.telegram_id=$1 AND m.chat_id=$2 AND m.eligible=TRUE AND m.eligible_from_day<=(NOW() AT TIME ZONE ch.timezone)::date",tg["id"].get<long long>(),chat_id);
            if(member.empty()) return response(http::status::forbidden,R"({"error":"not_a_group_member"})");
            const auto user_id=member[0]["id"].as<long long>();
            const auto streak=tx.exec_params("SELECT current_days,broken_days,status,broken_at,last_day_key::text AS last_day_key,to_char(broken_at AT TIME ZONE 'UTC','YYYYMMDDHH24MISSUS') AS restore_stamp FROM flame_streaks WHERE chat_id=$1 FOR UPDATE",chat_id);
            if(streak.empty() || streak[0]["status"].as<std::string>()!="BROKEN" || streak[0]["broken_at"].is_null() || streak[0]["broken_days"].as<int>()<=0)
                return response(http::status::conflict,R"({"error":"streak_not_restorable"})");
            const auto valid=tx.exec_params1("SELECT NOW() <= $1::timestamptz + ($2::bigint * INTERVAL '1 hour') AS valid",streak[0]["broken_at"].as<std::string>(),window_hours)["valid"].as<bool>();
            if(!valid) return response(http::status::conflict,R"({"error":"restore_window_expired"})");
            const auto restored=streak[0]["broken_days"].as<int>();
            const auto rate=optional_positive_env("FLAME_RESTORE_COINS_PER_DAY");
            if(rate<=0 || restored<=0 || rate>std::numeric_limits<long long>::max()/restored)
                return response(http::status::service_unavailable,R"({"error":"restore_not_configured"})");
            cost=rate*restored;
            if(confirmation["expectedDays"].get<int>()!=restored || confirmation["expectedCost"].get<long long>()!=cost)
                return response(http::status::conflict,json{{"error","quote_changed"},{"restoredDays",restored},{"duration",duration_label(restored)},{"coinsRequired",cost}}.dump());

            const auto daily=tx.exec_params1(
                "SELECT (NOW() AT TIME ZONE ch.timezone)::date::text AS day_key,"
                "(SELECT COUNT(*) FROM flame_members m WHERE m.chat_id=ch.id AND m.eligible=TRUE "
                "AND m.eligible_from_day<=(NOW() AT TIME ZONE ch.timezone)::date) AS required_count,"
                "(SELECT COUNT(*) FROM flame_daily_activity a JOIN flame_members m "
                "ON m.chat_id=a.chat_id AND m.user_id=a.user_id AND m.eligible=TRUE "
                "AND m.eligible_from_day<=a.day_key WHERE a.chat_id=ch.id "
                "AND a.day_key=(NOW() AT TIME ZONE ch.timezone)::date) AS active_count "
                "FROM flame_chats ch WHERE ch.id=$1",chat_id);
            const auto day_key=daily["day_key"].as<std::string>();
            const bool today_complete=daily["required_count"].as<long long>()>=2 &&
                daily["active_count"].as<long long>()>=daily["required_count"].as<long long>();
            const auto restored_current=restored+(today_complete?1:0);
            const auto key="streak-restore:"+std::to_string(chat_id)+":"+streak[0]["restore_stamp"].as<std::string>();
            wallet_adjust(tx,user_id,-cost,"streak_restore",key);
            tx.exec_params(
                "UPDATE flame_streaks SET current_days=$2,best_days=GREATEST(best_days,$2),"
                "broken_days=0,broken_at=NULL,status='ACTIVE',"
                "last_day_key=CASE WHEN $3 THEN $4::date ELSE $4::date-1 END WHERE chat_id=$1",
                chat_id,restored_current,today_complete,day_key);

            // Count an already-completed day at restoration and issue its
            // daily reward with the same idempotency key as normal completion.
            if(today_complete) {
                const auto daily_reward=optional_positive_env("FLAME_DAILY_REWARD_COINS");
                if(daily_reward>0) {
                    const auto rewarded=tx.exec_params(
                        "SELECT m.user_id FROM flame_members m JOIN flame_daily_activity a "
                        "ON a.chat_id=m.chat_id AND a.user_id=m.user_id AND a.day_key=$2::date "
                        "WHERE m.chat_id=$1 AND m.eligible=TRUE AND m.eligible_from_day<=$2::date "
                        "ORDER BY m.user_id",chat_id,day_key);
                    for(const auto& member_row:rewarded) {
                        const auto reward_user=member_row["user_id"].as<long long>();
                        const auto reward_key="daily-group-reward:"+std::to_string(chat_id)+":"+
                            day_key+":"+std::to_string(reward_user);
                        wallet_adjust(tx,reward_user,daily_reward,"group_daily_streak_reward",reward_key);
                    }
                }
            }
            const auto final_balance=tx.exec_params1(
                "SELECT coins FROM flame_users WHERE id=$1",user_id)["coins"].as<long long>();
            tx.commit();
            return response(http::status::ok,json{{"restoredDays",restored},{"currentDays",restored_current},
                {"todayCounted",today_complete},{"coinsSpent",cost},{"balance",final_balance}}.dump());
        } catch(const std::runtime_error& e) {
            const std::string message=e.what();
            if(message.find("Insufficient Flame Coins")!=std::string::npos)
                return response(http::status::payment_required,R"({"error":"insufficient_coins"})");
            std::cerr<<"Streak restore error: "<<e.what()<<std::endl;
            return response(http::status::conflict,R"({"error":"restore_conflict"})");
        } catch(const std::exception& e) {
            std::cerr<<"Streak restore error: "<<e.what()<<std::endl;
            return response(http::status::internal_server_error,R"({"error":"restore_error"})");
        }
    }

    if(path=="/api/achievements" && req.method()==http::verb::get) {
        auto auth_view=req[http::field::authorization]; std::string auth(auth_view.data(),auth_view.size());
        const std::string prefix="Bearer "; json tg;
        if(auth.rfind(prefix,0)!=0 || !verify_init_data(auth.substr(prefix.size()),env("BOT_TOKEN"),tg))
            return response(http::status::unauthorized,R"({"error":"unauthorized"})");
        try {
            pqxx::connection c(db_url()); pqxx::work tx(c);
            json from=tg; upsert_user(tx,from);
            const auto row=tx.exec_params1(
                "SELECT u.id,u.coins,"
                "(SELECT COUNT(DISTINCT a.day_key) FROM flame_daily_activity a WHERE a.user_id=u.id) AS active_days,"
                "(SELECT COUNT(DISTINCT m.chat_id) FROM flame_members m WHERE m.user_id=u.id AND m.eligible=TRUE) AS group_count,"
                "(SELECT COALESCE(MAX(s.best_days),0) FROM flame_streaks s JOIN flame_members m ON m.chat_id=s.chat_id WHERE m.user_id=u.id AND m.eligible=TRUE) AS best_streak,"
                "(SELECT COUNT(*) FROM flame_daily_activity a WHERE a.user_id=u.id) AS activity_marks "
                "FROM flame_users u WHERE u.telegram_id=$1",
                tg["id"].get<long long>());
            const auto user_id=row["id"].as<long long>();
            const auto days=row["active_days"].as<long long>();
            const auto groups=row["group_count"].as<long long>();
            const auto best_streak=row["best_streak"].as<long long>();
            const auto coins=row["coins"].as<long long>();
            const auto marks=row["activity_marks"].as<long long>();
            struct AchievementDef { const char* code; const char* title; const char* description; long long target; const char* category; const char* metric; };
            const std::vector<AchievementDef> definitions={
                {"first_activity","Первая отметка","Отметься в любом групповом огоньке",1,"activity","days"},
                {"week_activity","Неделя активности","Будь активен в 7 разных днях",7,"activity","days"},
                {"month_activity","Месяц активности","Набери активность в 30 разных днях",30,"activity","days"},
                {"hundred_days","100 дней","Набери активность в 100 разных днях",100,"activity","days"},
                {"ten_marks","Первые 10 отметок","Набери 10 групповых отметок активности",10,"activity","marks"},
                {"fifty_marks","50 отметок","Набери 50 групповых отметок активности",50,"activity","marks"},
                {"hundred_marks","100 отметок","Набери 100 групповых отметок активности",100,"activity","marks"},
                {"team_player","Командный игрок","Присоединись к двум группам",2,"community","groups"},
                {"three_groups","Своя компания","Присоединись к трём группам",3,"community","groups"},
                {"five_groups","Большая команда","Присоединись к пяти группам",5,"community","groups"},
                {"ten_groups","Flame-сообщество","Присоединись к десяти группам",10,"community","groups"},
                {"streak_week","Неделя огня","Поддержи серию группы 7 дней",7,"special","streak"},
                {"streak_month","Месяц огня","Поддержи серию группы 30 дней",30,"special","streak"},
                {"streak_fifty","50 дней огня","Поддержи серию группы 50 дней",50,"special","streak"},
                {"streak_hundred","Легенда Flame","Поддержи серию группы 100 дней",100,"special","streak"}
            };
            json items=json::array();
            for(const auto& item:definitions) {
                const std::string code=item.code;
                long long progress=0;
                const std::string metric=item.metric;
                if(metric=="days") progress=days;
                else if(metric=="groups") progress=groups;
                else if(metric=="streak") progress=best_streak;
                else if(metric=="coins") progress=coins;
                else if(metric=="marks") progress=marks;
                const auto target=item.target;
                if(progress>=target) {
                    tx.exec_params(
                        "INSERT INTO flame_user_achievements(user_id,code,progress_at_unlock) "
                        "VALUES($1,$2,$3) ON CONFLICT(user_id,code) DO NOTHING",
                        user_id,code,progress);
                }
                const auto saved=tx.exec_params(
                    "SELECT to_char(unlocked_at AT TIME ZONE 'UTC','YYYY-MM-DD\"T\"HH24:MI:SS.US\"Z\"') AS unlocked_at "
                    "FROM flame_user_achievements WHERE user_id=$1 AND code=$2",
                    user_id,code);
                const bool unlocked=!saved.empty();
                json achievement={{"code",code},{"title",item.title},{"description",item.description},
                    {"category",item.category},{"progress",unlocked?target:std::min(progress,target)},
                    {"target",target},{"unlocked",unlocked}};
                if(unlocked) achievement["unlockedAt"]=saved[0]["unlocked_at"].as<std::string>();
                items.push_back(std::move(achievement));
            }
            tx.commit();
            return response(http::status::ok,json{{"activeDays",days},{"groupCount",groups},
                {"bestStreak",best_streak},{"activityMarks",marks},{"achievements",items}}.dump());
        } catch(const std::exception& e) {
            std::cerr<<"Achievements API error: "<<e.what()<<std::endl;
            return response(http::status::internal_server_error,R"({"error":"achievements_error"})");
        }
    }

    if(path.rfind("/api/groups/",0)==0 &&
       path.size()>std::string("/api/groups/").size()+std::string("/leaderboard").size() &&
       path.substr(path.size()-std::string("/leaderboard").size())=="/leaderboard" &&
       req.method()==http::verb::get) {
        auto auth_view=req[http::field::authorization]; std::string auth(auth_view.data(),auth_view.size());
        const std::string prefix="Bearer "; json tg;
        if(auth.rfind(prefix,0)!=0 || !verify_init_data(auth.substr(prefix.size()),env("BOT_TOKEN"),tg))
            return response(http::status::unauthorized,R"({"error":"unauthorized"})");
        const auto suffix=std::string("/leaderboard");
        const auto id=path.substr(std::string("/api/groups/").size(),path.size()-std::string("/api/groups/").size()-suffix.size());
        long long group_telegram_id=0;
        const auto parsed=std::from_chars(id.data(),id.data()+id.size(),group_telegram_id);
        if(id.empty() || parsed.ec!=std::errc{} || parsed.ptr!=id.data()+id.size())
            return response(http::status::bad_request,R"({"error":"invalid_group_id"})");
        try {
            pqxx::connection c(db_url()); pqxx::read_transaction tx(c);
            const auto rows=tx.exec_params(
                "SELECT u.telegram_id::text,u.first_name,u.last_name,u.username,"
                "COUNT(DISTINCT a.day_key) AS active_days,"
                "BOOL_OR(COALESCE(a.day_key=(NOW() AT TIME ZONE ch.timezone)::date,FALSE)) AS active_today "
                "FROM flame_chats ch "
                "JOIN flame_members requester ON requester.chat_id=ch.id AND requester.eligible=TRUE "
                "AND requester.user_id=(SELECT id FROM flame_users WHERE telegram_id=$2) "
                "JOIN flame_members m ON m.chat_id=ch.id AND m.eligible=TRUE "
                "JOIN flame_users u ON u.id=m.user_id "
                "LEFT JOIN flame_daily_activity a ON a.chat_id=ch.id AND a.user_id=u.id "
                "WHERE ch.telegram_id=$1 GROUP BY u.id "
                "ORDER BY active_days DESC,active_today DESC,u.first_name,u.last_name NULLS FIRST,u.telegram_id",
                group_telegram_id,tg["id"].get<long long>());
            if(rows.empty()) {
                const auto exists=tx.exec_params("SELECT 1 FROM flame_chats WHERE telegram_id=$1",group_telegram_id);
                if(exists.empty()) return response(http::status::not_found,R"({"error":"group_not_found"})");
                return response(http::status::forbidden,R"({"error":"not_a_group_member"})");
            }
            json entries=json::array(); long long rank=0;
            for(const auto& row:rows) {
                ++rank;
                json entry={{"rank",rank},{"telegramId",row["telegram_id"].as<std::string>()},
                    {"firstName",row["first_name"].as<std::string>()},
                    {"activeDays",row["active_days"].as<long long>()},
                    {"activeToday",row["active_today"].as<bool>()}};
                if(!row["last_name"].is_null()) entry["lastName"]=row["last_name"].as<std::string>();
                if(!row["username"].is_null()) entry["username"]=row["username"].as<std::string>();
                entries.push_back(std::move(entry));
            }
            return response(http::status::ok,json{{"groupTelegramId",std::to_string(group_telegram_id)},{"entries",entries}}.dump());
        } catch(const std::exception& e) {
            std::cerr<<"Leaderboard API error: "<<e.what()<<std::endl;
            return response(http::status::internal_server_error,R"({"error":"leaderboard_error"})");
        }
    }

    if(path=="/api/friends/leaderboard" && req.method()==http::verb::get) {
        auto auth_view=req[http::field::authorization]; std::string auth(auth_view.data(),auth_view.size());
        const std::string prefix="Bearer "; json tg;
        if(auth.rfind(prefix,0)!=0 || !verify_init_data(auth.substr(prefix.size()),env("BOT_TOKEN"),tg))
            return response(http::status::unauthorized,R"({"error":"unauthorized"})");
        try {
            pqxx::connection c(db_url()); pqxx::read_transaction tx(c);
            const auto rows=tx.exec_params(
                "SELECT u.telegram_id::text,u.first_name,u.last_name,u.username,"
                "COUNT(DISTINCT a.day_key) AS active_days,"
                "BOOL_OR(COALESCE(a.day_key=(NOW() AT TIME ZONE ch.timezone)::date,FALSE)) AS active_today "
                "FROM flame_users me "
                "JOIN flame_members mine ON mine.user_id=me.id AND mine.eligible=TRUE "
                "JOIN flame_chats ch ON ch.id=mine.chat_id "
                "JOIN flame_members m ON m.chat_id=ch.id AND m.eligible=TRUE AND m.user_id<>me.id "
                "JOIN flame_users u ON u.id=m.user_id "
                "LEFT JOIN flame_daily_activity a ON a.chat_id=ch.id AND a.user_id=u.id "
                "WHERE me.telegram_id=$1 GROUP BY u.id "
                "ORDER BY active_days DESC,active_today DESC,u.first_name,u.last_name NULLS FIRST,u.telegram_id",
                tg["id"].get<long long>());
            json entries=json::array(); long long rank=0;
            for(const auto& row:rows) {
                ++rank;
                json entry={{"rank",rank},{"telegramId",row["telegram_id"].as<std::string>()},
                    {"firstName",row["first_name"].as<std::string>()},
                    {"activeDays",row["active_days"].as<long long>()},
                    {"activeToday",row["active_today"].as<bool>()}};
                if(!row["last_name"].is_null()) entry["lastName"]=row["last_name"].as<std::string>();
                if(!row["username"].is_null()) entry["username"]=row["username"].as<std::string>();
                entries.push_back(std::move(entry));
            }
            return response(http::status::ok,json{{"entries",entries}}.dump());
        } catch(const std::exception& e) {
            std::cerr<<"Friends leaderboard API error: "<<e.what()<<std::endl;
            return response(http::status::internal_server_error,R"({"error":"friends_leaderboard_error"})");
        }
    }

    if(path=="/api/wallet" && req.method()==http::verb::get) {
        auto auth_view=req[http::field::authorization]; std::string auth(auth_view.data(),auth_view.size());
        const std::string prefix="Bearer "; json tg;
        if(auth.rfind(prefix,0)!=0 || !verify_init_data(auth.substr(prefix.size()),env("BOT_TOKEN"),tg))
            return response(http::status::unauthorized,R"({"error":"unauthorized"})");
        try {
            pqxx::connection c(db_url()); pqxx::work tx(c);
            json from=tg; upsert_user(tx,from);
            auto user=tx.exec_params1("SELECT id,coins FROM flame_users WHERE telegram_id=$1",tg["id"].get<long long>());
            auto rows=tx.exec_params(
                "SELECT delta,reason,balance_after,created_at FROM flame_wallet_transactions WHERE user_id=$1 ORDER BY id DESC LIMIT 30",
                user["id"].as<long long>());
            json history=json::array();
            for(const auto& row:rows) history.push_back({
                {"delta",row["delta"].as<long long>()},
                {"reason",row["reason"].as<std::string>()},
                {"balanceAfter",row["balance_after"].as<long long>()},
                {"createdAt",row["created_at"].as<std::string>()}
            });
            json out={{"balance",user["coins"].as<long long>()},{"transactions",history}};
            tx.commit();
            return response(http::status::ok,out.dump());
        } catch(const std::exception& e) {
            std::cerr<<"Wallet read error: "<<e.what()<<std::endl;
            return response(http::status::internal_server_error,R"({"error":"wallet_error"})");
        }
    }

    if(path=="/api/me" && req.method()==http::verb::get) {
        auto auth_view=req[http::field::authorization]; std::string auth(auth_view.data(),auth_view.size()); const std::string prefix="Bearer ";
        if(auth.rfind(prefix,0)!=0) return response(http::status::unauthorized,R"({"error":"unauthorized"})");
        json tg; if(!verify_init_data(auth.substr(prefix.size()),env("BOT_TOKEN"),tg)) return response(http::status::unauthorized,R"({"error":"invalid_init_data"})");
        try {
            pqxx::connection c(db_url()); pqxx::work tx(c);
            json from=tg; upsert_user(tx,from);
            auto r=tx.exec_params1("SELECT telegram_id::text,username,first_name,last_name,coins FROM flame_users WHERE telegram_id=$1",tg["id"].get<long long>()); tx.commit();
            json out={{"telegramId",r["telegram_id"].as<std::string>()},{"firstName",r["first_name"].as<std::string>()},{"coins",r["coins"].as<long long>()}};
            if(!r["username"].is_null()) out["username"]=r["username"].as<std::string>();
            if(!r["last_name"].is_null()) out["lastName"]=r["last_name"].as<std::string>();
            if(tg.contains("photo_url") && tg["photo_url"].is_string()) {
                const auto photo=tg["photo_url"].get<std::string>();
                if(photo.rfind("https://",0)==0 && photo.size()<=2048) out["photoUrl"]=photo;
            }
            return response(http::status::ok,out.dump());
        } catch(...) { return response(http::status::internal_server_error,R"({"error":"database_error"})"); }
    }
    if(path.rfind("/api/profile/",0)==0 && req.method()==http::verb::get) {
        auto auth_view=req[http::field::authorization]; std::string auth(auth_view.data(),auth_view.size()); const std::string prefix="Bearer "; json tg;
        if(auth.rfind(prefix,0)!=0 || !verify_init_data(auth.substr(prefix.size()),env("BOT_TOKEN"),tg)) return response(http::status::unauthorized,R"({"error":"unauthorized"})");
        try {
            const auto id=path.substr(std::string("/api/profile/").size());
            long long target_telegram_id=0;
            const auto parsed_id=std::from_chars(id.data(),id.data()+id.size(),target_telegram_id);
            if(id.empty() || parsed_id.ec!=std::errc{} || parsed_id.ptr!=id.data()+id.size() || target_telegram_id<=0)
                return response(http::status::bad_request,R"({"error":"invalid_id"})");
            pqxx::connection c(db_url()); pqxx::read_transaction tx(c);
            auto r=tx.exec_params("SELECT target.telegram_id::text,target.username,target.first_name,target.last_name FROM flame_users target WHERE target.telegram_id=$1 AND EXISTS (SELECT 1 FROM flame_members requester_member JOIN flame_members target_member ON target_member.chat_id=requester_member.chat_id WHERE requester_member.user_id=(SELECT id FROM flame_users WHERE telegram_id=$2) AND target_member.user_id=target.id AND requester_member.eligible=TRUE AND target_member.eligible=TRUE)",target_telegram_id,tg["id"].get<long long>());
            if(r.empty()) return response(http::status::not_found,R"({"error":"not_found"})");
            json out={{"telegramId",r[0]["telegram_id"].as<std::string>()},{"firstName",r[0]["first_name"].as<std::string>()},{"telegramUrl",r[0]["username"].is_null()?"tg://user?id="+id:"https://t.me/"+r[0]["username"].as<std::string>()}};
            if(!r[0]["username"].is_null()) out["username"]=r[0]["username"].as<std::string>();
            if(!r[0]["last_name"].is_null()) out["lastName"]=r[0]["last_name"].as<std::string>();
            return response(http::status::ok,out.dump());
        } catch(...) { return response(http::status::internal_server_error,R"({"error":"database_error"})"); }
    }
    return response(http::status::not_found,R"({"error":"not_found"})");
}
static void serve(tcp::socket socket) {
    try {
        timeval timeout{15,0};
        setsockopt(socket.native_handle(),SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout));
        setsockopt(socket.native_handle(),SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout));
        beast::flat_buffer buffer;
        http::request_parser<http::string_body> parser;
        parser.body_limit(1024 * 1024);
        http::read(socket,buffer,parser);
        auto req=parser.release();
        auto res=route(req);
        const auto origin_view=req[http::field::origin];
        const std::string request_origin(origin_view.data(),origin_view.size());
        const auto allowed_origin=url_origin(env("WEBAPP_URL"));
        if(!request_origin.empty()) {
            res.set(http::field::vary,"Origin");
            if(!allowed_origin.empty() && request_origin==allowed_origin)
                res.set(http::field::access_control_allow_origin,allowed_origin);
        }
        http::write(socket,res);
        beast::error_code ec; socket.shutdown(tcp::socket::shutdown_send,ec);
    } catch(const std::exception& e) { std::cerr<<"HTTP error: "<<e.what()<<std::endl; }
}
int main() {
    std::thread expiry;
    std::vector<std::pair<std::thread,std::shared_ptr<std::atomic<bool>>>> workers;
    try {
        if(db_url().empty()) throw std::runtime_error("DATABASE_URL is required");
        std::signal(SIGINT,request_shutdown);
        std::signal(SIGTERM,request_shutdown);
        curl_global_init(CURL_GLOBAL_DEFAULT);
        optional_positive_env("FLAME_DAILY_REWARD_COINS");
        optional_positive_env("FLAME_RESTORE_COINS_PER_DAY");
        restore_window_hours();
        support_outbox_poll_seconds();
        support_outbox_retry_seconds();
        db_migrate();
        if(!env("BOT_TOKEN").empty()) configure_menu_button();
        if(!env("BOT_TOKEN").empty() && !public_api_url().empty() && !env("TELEGRAM_WEBHOOK_SECRET").empty()) {
            auto hook=telegram_call("setWebhook",{{"url",public_api_url()+"/telegram/webhook"},{"secret_token",env("TELEGRAM_WEBHOOK_SECRET")},{"allowed_updates",json::array({"message","callback_query"})}});
            std::cout<<"Telegram webhook setup: "<<hook.dump()<<std::endl;
        }
        expire_streaks();
        deliver_support_outbox();
        expiry=std::thread([] {
            auto next_expiry=std::chrono::steady_clock::now()+std::chrono::minutes(1);
            while(!stop_requested.load()) {
                std::unique_lock<std::mutex> lock(shutdown_mutex);
                shutdown_cv.wait_for(lock,std::chrono::seconds(support_outbox_poll_seconds()),[] { return stop_requested.load(); });
                lock.unlock();
                if(stop_requested.load()) break;
                deliver_support_outbox();
                const auto now=std::chrono::steady_clock::now();
                if(now>=next_expiry) {
                    expire_streaks();
                    next_expiry=now+std::chrono::minutes(1);
                }
            }
        });
        const auto raw_port=std::stoi(env("PORT","3000"));
        if(raw_port<1 || raw_port>65535) throw std::runtime_error("PORT must be between 1 and 65535");
        const auto port=static_cast<unsigned short>(raw_port);
        asio::io_context ioc{1};
        tcp::acceptor acceptor{ioc};
        acceptor.open(tcp::v4());
        acceptor.set_option(asio::socket_base::reuse_address(true));
        acceptor.bind({tcp::v4(),port});
        acceptor.listen(asio::socket_base::max_listen_connections);
        acceptor.non_blocking(true);
        std::cout<<"Flame C++ backend listening on "<<port<<std::endl;
        while(!stop_requested.load()) {
            for(auto it=workers.begin();it!=workers.end();) {
                if(it->second->load()) { if(it->first.joinable()) it->first.join(); it=workers.erase(it); }
                else ++it;
            }
            tcp::socket socket{ioc}; beast::error_code ec;
            acceptor.accept(socket,ec);
            if(ec==asio::error::would_block || ec==asio::error::try_again) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            if(ec) {
                if(stop_requested.load() || ec==asio::error::operation_aborted) break;
                throw beast::system_error(ec);
            }
            if(workers.size()>=64) {
                auto busy=response(http::status::service_unavailable,R"({"error":"server_busy"})");
                http::write(socket,busy,ec);
                socket.shutdown(tcp::socket::shutdown_both,ec);
                socket.close(ec);
                continue;
            }
            auto done=std::make_shared<std::atomic<bool>>(false);
            workers.emplace_back(std::thread([sock=std::move(socket),done]() mutable { serve(std::move(sock)); done->store(true); }),done);
        }
        beast::error_code ignored; acceptor.close(ignored);
        stop_requested.store(true); shutdown_cv.notify_all();
        if(expiry.joinable()) expiry.join();
        for(auto& worker:workers) if(worker.first.joinable()) worker.first.join();
        curl_global_cleanup();
        std::cout<<"Flame backend stopped gracefully"<<std::endl;
        return 0;
    } catch(const std::exception& e) {
        stop_requested.store(true); shutdown_cv.notify_all();
        if(expiry.joinable()) expiry.join();
        for(auto& worker:workers) if(worker.first.joinable()) worker.first.join();
        curl_global_cleanup();
        std::cerr<<"Fatal: "<<e.what()<<std::endl; return 1;
    }
}
