#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "microdns/api.hpp"
#include "microdns/cache.hpp"
#include "microdns/dns_question.hpp"
#include "microdns/wire_bytes.hpp"
#include "microdns/static_files.hpp"

using namespace microdns;
using nlohmann::json;

namespace {

ApiRequest req(std::string method, std::string target, std::string body = {}) {
    ApiRequest r;
    r.method = std::move(method);
    auto q = target.find('?');
    r.path = target.substr(0, q);
    if (q != std::string::npos) {
        r.query = target.substr(q + 1);
    }
    r.body = std::move(body);
    return r;
}

class ApiTest : public ::testing::Test {
protected:
    ApiTest() : store_(std::move(*RecordStore::open(":memory:"))), api_(store_, std::nullopt) {}

    ApiResponse call(std::string method, std::string target, std::string body = {}) {
        return api_.handle(req(std::move(method), std::move(target), std::move(body)));
    }

    json post(const json& body) {
        auto r = call("POST", "/records", body.dump());
        EXPECT_EQ(r.status, 201) << r.body_text();
        return r.body.value_or(json());
    }

    RecordStore store_;
    Api api_;
};

std::string error_of(const ApiResponse& r) {
    EXPECT_TRUE(r.body && r.body->contains("error")) << r.body_text();
    return r.body ? r.body->value("error", std::string()) : std::string();
}

} // namespace

// --- helpers ---

TEST(ConstantTimeEqual, ComparesContent) {
    EXPECT_TRUE(constant_time_equal("secret", "secret"));
    EXPECT_TRUE(constant_time_equal("", ""));
    EXPECT_FALSE(constant_time_equal("secret", "secreT"));
    EXPECT_FALSE(constant_time_equal("secret", "secret2"));
    EXPECT_FALSE(constant_time_equal("secret", ""));
    EXPECT_FALSE(constant_time_equal(std::string_view("a\0", 2), "a"));
}

TEST(ParseQueryString, DecodesPairs) {
    auto p = parse_query_string("name=a.test&owner=team+a&type=%41&flag&&x=");
    ASSERT_TRUE(p);
    ASSERT_EQ(p->size(), 5u);
    EXPECT_EQ((*p)[0], (std::pair<std::string, std::string>{"name", "a.test"}));
    EXPECT_EQ((*p)[1].second, "team a");
    EXPECT_EQ((*p)[2].second, "A");
    EXPECT_EQ((*p)[3], (std::pair<std::string, std::string>{"flag", ""}));
    EXPECT_EQ((*p)[4], (std::pair<std::string, std::string>{"x", ""}));
}

TEST(ParseQueryString, RejectsBadEscapes) {
    EXPECT_FALSE(parse_query_string("a=%4"));
    EXPECT_FALSE(parse_query_string("a=%zz"));
    EXPECT_FALSE(parse_query_string("a=%"));
}

TEST(ApiRequest, HeaderLookupIsCaseInsensitive) {
    ApiRequest r;
    r.headers = {{"authorization", "Bearer x"}};
    EXPECT_EQ(r.header("Authorization"), "Bearer x");
    EXPECT_FALSE(r.header("content-type"));
}

// --- auth ---

class ApiAuthTest : public ::testing::Test {
protected:
    ApiAuthTest() : store_(std::move(*RecordStore::open(":memory:"))), api_(store_, std::string("s3cret")) {}

    ApiResponse call(std::string target, std::optional<std::string> auth) {
        auto r = req("GET", std::move(target));
        if (auth) {
            r.headers.emplace_back("authorization", *auth);
        }
        return api_.handle(r);
    }

    RecordStore store_;
    Api api_;
};

TEST_F(ApiAuthTest, MissingKeyGets401WithChallenge) {
    auto r = call("/records", std::nullopt);
    EXPECT_EQ(r.status, 401);
    EXPECT_EQ(r.header("WWW-Authenticate"), "Bearer");
    EXPECT_FALSE(error_of(r).empty());
}

TEST_F(ApiAuthTest, WrongKeyGets401) {
    EXPECT_EQ(call("/records", "Bearer wrong").status, 401);
    EXPECT_EQ(call("/records", "Bearer s3cre").status, 401);
    EXPECT_EQ(call("/records", "Bearer s3cret2").status, 401);
    EXPECT_EQ(call("/records", "Basic s3cret").status, 401);
    EXPECT_EQ(call("/records", "s3cret").status, 401);
    EXPECT_EQ(call("/records", "Bearer").status, 401);
    EXPECT_EQ(call("/records", "Bearer ").status, 401);
}

TEST_F(ApiAuthTest, RightKeyIsAccepted) {
    EXPECT_EQ(call("/records", "Bearer s3cret").status, 200);
    EXPECT_EQ(call("/records", "bearer s3cret").status, 200);
}

TEST_F(ApiAuthTest, HealthzIsExempt) {
    EXPECT_EQ(call("/healthz", std::nullopt).status, 200);
}

TEST_F(ApiAuthTest, UnknownPathsNeedAuthToo) {
    EXPECT_EQ(call("/nope", std::nullopt).status, 401);
    EXPECT_EQ(call("/nope", "Bearer s3cret").status, 404);
}

// --- static files ---

namespace {

constexpr std::array<StaticFile, 2> client_files{{
    {"/index.html", "text/html; charset=utf-8", "<!doctype html>"},
    {"/assets/index-abc123.js", "text/javascript; charset=utf-8", "console.log(1)"},
}};

class ApiStaticTest : public ::testing::Test {
protected:
    ApiStaticTest()
        : store_(std::move(*RecordStore::open(":memory:"))),
          api_(store_, std::string("s3cret"), {}, nullptr, StaticFiles(client_files)) {}

    ApiResponse call(std::string method, std::string target) {
        return api_.handle(req(std::move(method), std::move(target)));
    }

    RecordStore store_;
    Api api_;
};

} // namespace

TEST_F(ApiStaticTest, RootServesIndexWithoutKey) {
    auto r = call("GET", "/");
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.header("Content-Type"), "text/html; charset=utf-8");
    EXPECT_EQ(r.header("Cache-Control"), "no-cache");
    EXPECT_EQ(r.body_text(), "<!doctype html>");
    EXPECT_FALSE(r.omit_body);
    EXPECT_EQ(call("GET", "/index.html").body_text(), "<!doctype html>");
}

TEST_F(ApiStaticTest, HashedAssetsAreCachedForever) {
    auto r = call("GET", "/assets/index-abc123.js");
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.header("Content-Type"), "text/javascript; charset=utf-8");
    EXPECT_EQ(r.header("Cache-Control"), "public, max-age=31536000, immutable");
    EXPECT_EQ(r.body_text(), "console.log(1)");
}

TEST_F(ApiStaticTest, HeadSendsHeadersOnly) {
    auto r = call("HEAD", "/");
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.header("Content-Type"), "text/html; charset=utf-8");
    EXPECT_TRUE(r.omit_body);
    EXPECT_EQ(r.body_text(), "<!doctype html>");
}

TEST_F(ApiStaticTest, OtherMethodsGet405) {
    for (const char* method : {"POST", "PUT", "DELETE"}) {
        auto r = call(method, "/");
        EXPECT_EQ(r.status, 405) << method;
        EXPECT_EQ(r.header("Allow"), "GET, HEAD") << method;
        EXPECT_FALSE(error_of(r).empty());
    }
}

TEST_F(ApiStaticTest, ApiPathsStillNeedTheKey) {
    EXPECT_EQ(call("GET", "/records").status, 401);
    EXPECT_EQ(call("GET", "/assets/missing.js").status, 401);
    EXPECT_EQ(call("GET", "/healthz").status, 200);
}

TEST_F(ApiAuthTest, RootIsNotFoundWithoutAClient) {
    auto r = call("/", "Bearer s3cret");
    EXPECT_EQ(r.status, 404);
    EXPECT_FALSE(error_of(r).empty());
}

TEST(ApiAuth, EmptyKeyMeansOpen) {
    auto store = std::move(*RecordStore::open(":memory:"));
    Api api(store, std::string());
    EXPECT_EQ(api.handle(req("GET", "/records")).status, 200);
}

// --- routing ---

TEST_F(ApiTest, UnknownPathsGet404) {
    for (const char* path : {"/", "/record", "/records/", "/records/1/x", "/healthz/x", "/recordsx"}) {
        auto r = call("GET", path);
        EXPECT_EQ(r.status, 404) << path;
        EXPECT_FALSE(error_of(r).empty());
        EXPECT_EQ(r.header("content-type"), "application/json");
    }
}

TEST_F(ApiTest, WrongMethodsGet405) {
    EXPECT_EQ(call("PATCH", "/records").status, 405);
    EXPECT_EQ(call("POST", "/records/1").status, 405);
    EXPECT_EQ(call("PATCH", "/records/1").status, 405);
    EXPECT_EQ(call("POST", "/healthz").status, 405);
    EXPECT_EQ(call("DELETE", "/healthz").status, 405);
}

TEST_F(ApiTest, OversizedBodyGets413) {
    std::string body(Api::max_body_size + 1, ' ');
    auto r = call("POST", "/records", body);
    EXPECT_EQ(r.status, 413);
    EXPECT_FALSE(error_of(r).empty());
    EXPECT_EQ(store_.list().size(), 0u);
}

TEST_F(ApiTest, Healthz) {
    auto r = call("GET", "/healthz");
    EXPECT_EQ(r.status, 200);
    ASSERT_TRUE(r.body);
    EXPECT_EQ(r.body->at("status"), "ok");
    EXPECT_EQ(r.body->at("upstreams"), json::array());
    EXPECT_EQ(r.body->at("cache_size"), 0);
    EXPECT_EQ(r.body->at("query_log_size"), 0);
    EXPECT_TRUE(r.body->at("started").is_string());
}

TEST(ApiHealth, ReportsTheConfiguration) {
    auto store = std::move(*RecordStore::open(":memory:"));
    QueryLogBuffer log(1000);
    Cache cache(10000, 300);
    Api::Options options;
    options.api_key = "key";
    options.query_log = &log;
    options.cache = &cache;
    options.started = std::chrono::sys_days{std::chrono::December / 9 / 2026} + std::chrono::hours(10);
    options.upstreams = {"1.1.1.1:53", "[2606:4700::1111]:53"};
    Api api(store, std::move(options));
    auto r = api.handle(req("GET", "/healthz"));
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, json::parse(R"({"status": "ok", "started": "2026-12-09T10:00:00.000Z",
        "upstreams": ["1.1.1.1:53", "[2606:4700::1111]:53"], "cache_size": 10000,
        "query_log_size": 1000})"));
}

TEST(ApiHealth, Reports503WhenDnsIsStopped) {
    auto store = std::move(*RecordStore::open(":memory:"));
    bool running = true;
    Api api(store, std::string("key"), [&running] { return running; });
    EXPECT_EQ(api.handle(req("GET", "/healthz")).status, 200);
    running = false;
    auto r = api.handle(req("GET", "/healthz"));
    EXPECT_EQ(r.status, 503);
    EXPECT_EQ(r.header("Content-Type"), "application/json");
    ASSERT_TRUE(r.body);
    EXPECT_EQ(r.body->at("status"), "dns stopped");
    EXPECT_TRUE(r.body->contains("started"));
    EXPECT_TRUE(r.body->contains("upstreams"));
    EXPECT_TRUE(r.body->contains("cache_size"));
    EXPECT_TRUE(r.body->contains("query_log_size"));
}

// --- POST /records ---

TEST_F(ApiTest, PostSingleRecord) {
    auto r = call("POST", "/records", R"({"name":"API.Test.","type":"a","address":"192.0.2.1","ttl":60})");
    ASSERT_EQ(r.status, 201) << r.body_text();
    EXPECT_EQ(r.header("Content-Type"), "application/json");
    ASSERT_TRUE(r.body->is_object());
    EXPECT_EQ((*r.body)["name"], "api.test");
    EXPECT_EQ((*r.body)["type"], "A");
    EXPECT_EQ((*r.body)["address"], "192.0.2.1");
    EXPECT_EQ((*r.body)["ttl"], 60);
    EXPECT_TRUE((*r.body)["id"].is_string());
    EXPECT_FALSE(r.body->contains("owner"));
}

TEST_F(ApiTest, PostArrayKeepsInputOrder) {
    auto body = post(json::array({
        {{"name", "b.test"}, {"type", "A"}, {"address", "192.0.2.2"}},
        {{"name", "a.test"}, {"type", "TXT"}, {"text", "hello"}, {"owner", "team"}},
    }));
    ASSERT_TRUE(body.is_array());
    ASSERT_EQ(body.size(), 2u);
    EXPECT_EQ(body[0]["name"], "b.test");
    EXPECT_EQ(body[1]["text"], "hello");
    EXPECT_EQ(body[1]["owner"], "team");
}

TEST_F(ApiTest, PostDuplicateReturnsExistingWith200) {
    auto first = post({{"name", "a.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"ttl", 60}});
    auto r = call("POST", "/records",
                  json{{"name", "a.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"ttl", 300}}.dump());
    ASSERT_EQ(r.status, 200) << r.body_text();
    EXPECT_EQ(first["id"], (*r.body)["id"]);
    EXPECT_EQ((*r.body)["ttl"], 60);
    EXPECT_EQ(store_.list().size(), 1u);
}

TEST_F(ApiTest, PostArrayOfDuplicatesGets200AndAnyNewRecordGets201) {
    post({{"name", "a.test"}, {"type", "A"}, {"address", "192.0.2.1"}});
    const json dup = {{"name", "a.test"}, {"type", "A"}, {"address", "192.0.2.1"}};
    auto all_dup = call("POST", "/records", json::array({dup, dup}).dump());
    EXPECT_EQ(all_dup.status, 200) << all_dup.body_text();
    ASSERT_TRUE(all_dup.body->is_array());
    EXPECT_EQ(all_dup.body->size(), 2u);

    auto mixed = call("POST", "/records",
                      json::array({dup, {{"name", "b.test"}, {"type", "A"}, {"address", "192.0.2.2"}}}).dump());
    EXPECT_EQ(mixed.status, 201) << mixed.body_text();
    EXPECT_EQ(store_.list().size(), 2u);
}

TEST_F(ApiTest, PostEmptyArrayGets200) {
    auto r = call("POST", "/records", "[]");
    EXPECT_EQ(r.status, 200) << r.body_text();
    EXPECT_EQ(r.body, json::array());
}

TEST_F(ApiTest, PostInvalidJsonGets400) {
    auto r = call("POST", "/records", "{not json");
    EXPECT_EQ(r.status, 400);
    EXPECT_FALSE(error_of(r).empty());
    EXPECT_EQ(call("POST", "/records", "").status, 400);
    EXPECT_EQ(call("POST", "/records", "42").status, 400);
    EXPECT_EQ(call("POST", "/records", R"("a")").status, 400);
}

TEST_F(ApiTest, PostInvalidRecordGets400) {
    auto r = call("POST", "/records", R"({"name":"a.test","type":"A","address":"nope"})");
    EXPECT_EQ(r.status, 400);
    EXPECT_FALSE(error_of(r).empty());
}

TEST_F(ApiTest, PostArrayIsAllOrNothing) {
    auto r = call("POST", "/records",
                  R"([{"name":"a.test","type":"A","address":"192.0.2.1"},
                      {"name":"b.test","type":"A","address":"bad"}])");
    EXPECT_EQ(r.status, 400);
    EXPECT_NE(error_of(r).find("record 1"), std::string::npos) << error_of(r);
    EXPECT_EQ(store_.list().size(), 0u);
}

TEST_F(ApiTest, PostCnameConflictGets409) {
    post({{"name", "a.test"}, {"type", "A"}, {"address", "192.0.2.1"}});
    auto r = call("POST", "/records", R"({"name":"a.test","type":"CNAME","target":"b.test"})");
    EXPECT_EQ(r.status, 409);
    EXPECT_FALSE(error_of(r).empty());

    auto batch = call("POST", "/records",
                      R"([{"name":"c.test","type":"A","address":"192.0.2.3"},
                          {"name":"c.test","type":"CNAME","target":"b.test"}])");
    EXPECT_EQ(batch.status, 409);
    EXPECT_EQ(store_.list().size(), 1u);
}

// --- GET /records ---

class ApiListTest : public ApiTest {
protected:
    ApiListTest() {
        post(json::array({
            {{"name", "a.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"owner", "x"}},
            {{"name", "a.test"}, {"type", "TXT"}, {"text", "t"}, {"owner", "y"}},
            {{"name", "*.b.test"}, {"type", "A"}, {"address", "192.0.2.2"}, {"owner", "x"}},
            {{"name", "c.test"}, {"type", "A"}, {"address", "192.0.2.3"}},
        }));
    }

    std::size_t count(const std::string& target) {
        auto r = call("GET", target);
        EXPECT_EQ(r.status, 200) << target << " " << r.body_text();
        return r.body ? r.body->size() : 0;
    }
};

TEST_F(ApiListTest, NoFiltersListsAll) {
    auto r = call("GET", "/records");
    ASSERT_EQ(r.status, 200);
    ASSERT_TRUE(r.body->is_array());
    EXPECT_EQ(r.body->size(), 4u);
}

TEST_F(ApiListTest, Filters) {
    EXPECT_EQ(count("/records?name=A.TEST."), 2u);
    EXPECT_EQ(count("/records?type=a"), 3u);
    EXPECT_EQ(count("/records?owner=x"), 2u);
    EXPECT_EQ(count("/records?owner=x&type=A&name=a.test"), 1u);
    EXPECT_EQ(count("/records?name=*.b.test"), 1u);
    EXPECT_EQ(count("/records?name=%2A.b.test"), 1u);
    EXPECT_EQ(count("/records?name=x.b.test"), 0u);
    EXPECT_EQ(count("/records?type=MX"), 0u);
}

TEST_F(ApiListTest, BadFiltersGet400) {
    for (const char* target : {"/records?type=NS", "/records?name=bad..name", "/records?owner=",
                               "/records?bogus=1", "/records?all=true", "/records?name=a.test&name=c.test",
                               "/records?name=%zz"}) {
        auto r = call("GET", target);
        EXPECT_EQ(r.status, 400) << target;
        EXPECT_FALSE(error_of(r).empty());
    }
}

// --- GET/DELETE /records/{id} ---

TEST_F(ApiTest, GetById) {
    auto created = post({{"name", "a.test"}, {"type", "A"}, {"address", "192.0.2.1"}});
    std::string id = created["id"];
    auto r = call("GET", "/records/" + id);
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, created);
    EXPECT_EQ(call("GET", "/records/999").status, 404);
    EXPECT_EQ(call("GET", "/records/abc").status, 404);
}

TEST_F(ApiTest, DeleteById) {
    auto created = post({{"name", "a.test"}, {"type", "A"}, {"address", "192.0.2.1"}});
    std::string id = created["id"];
    auto r = call("DELETE", "/records/" + id);
    EXPECT_EQ(r.status, 204);
    EXPECT_FALSE(r.body);
    EXPECT_EQ(r.body_text(), "");
    EXPECT_EQ(store_.list().size(), 0u);

    auto again = call("DELETE", "/records/" + id);
    EXPECT_EQ(again.status, 404);
    EXPECT_FALSE(error_of(again).empty());
}

// --- DELETE /records ---

TEST_F(ApiListTest, DeleteByFilter) {
    auto r = call("DELETE", "/records?owner=x");
    ASSERT_EQ(r.status, 200) << r.body_text();
    EXPECT_EQ(r.body, (json{{"deleted", 2}}));
    EXPECT_EQ(store_.list().size(), 2u);

    auto none = call("DELETE", "/records?owner=nobody");
    EXPECT_EQ(none.body, (json{{"deleted", 0}}));
}

TEST_F(ApiListTest, DeleteAll) {
    auto r = call("DELETE", "/records?all=true");
    ASSERT_EQ(r.status, 200);
    EXPECT_EQ(r.body, (json{{"deleted", 4}}));
    EXPECT_EQ(store_.list().size(), 0u);
}

TEST_F(ApiListTest, DeleteRejectsBadCombinations) {
    for (const char* target : {"/records", "/records?all=true&owner=x", "/records?all=false",
                               "/records?type=NS", "/records?bogus=1", "/records?all=true&all=true"}) {
        auto r = call("DELETE", target);
        EXPECT_EQ(r.status, 400) << target;
        EXPECT_FALSE(error_of(r).empty());
    }
    EXPECT_EQ(store_.list().size(), 4u);
}

// --- PUT /records/{id} (update one record) ---

TEST_F(ApiTest, PutByIdUpdatesTheRecordInPlace) {
    json old = post({{"name", "api.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"owner", "a"}, {"ttl", 60}});
    const std::string id = old["id"];

    auto r = call("PUT", "/records/" + id,
                  json{{"name", "API.test."}, {"type", "a"}, {"address", "192.0.2.9"}}.dump());
    ASSERT_EQ(r.status, 200) << r.body_text();
    ASSERT_TRUE(r.body);
    EXPECT_EQ((*r.body)["id"], id);
    EXPECT_EQ((*r.body)["address"], "192.0.2.9");
    EXPECT_EQ((*r.body)["ttl"], 0);
    EXPECT_FALSE(r.body->contains("owner"));

    auto got = call("GET", "/records/" + id);
    EXPECT_EQ(got.body, r.body);
}

TEST_F(ApiTest, PutByIdOfAnUnknownRecordIs404) {
    auto r = call("PUT", "/records/42", json{{"name", "api.test"}, {"type", "A"}, {"address", "192.0.2.1"}}.dump());
    EXPECT_EQ(r.status, 404);
    EXPECT_FALSE(error_of(r).empty());
}

TEST_F(ApiTest, PutByIdRejectsBadBodiesAndOtherNamesOrTypes) {
    json old = post({{"name", "api.test"}, {"type", "A"}, {"address", "192.0.2.1"}});
    const std::string target = "/records/" + old["id"].get<std::string>();
    for (const std::string& body : {std::string("nope"), std::string("[]"),
                                   std::string(R"({"name":"api.test","type":"A"})"),
                                   std::string(R"({"name":"web.test","type":"A","address":"192.0.2.2"})"),
                                   std::string(R"({"name":"api.test","type":"TXT","text":"t"})")}) {
        auto r = call("PUT", target, body);
        EXPECT_EQ(r.status, 400) << body;
        EXPECT_FALSE(error_of(r).empty()) << body;
    }
    EXPECT_EQ(store_.get(old["id"].get<std::string>())->data, RecordData(*Ipv4Address::parse("192.0.2.1")));
}

TEST_F(ApiTest, PutByIdConflictsWithAnotherRecordOrACnameRule) {
    json first = post({{"name", "api.test"}, {"type", "A"}, {"address", "192.0.2.1"}});
    json second = post({{"name", "api.test"}, {"type", "A"}, {"address", "192.0.2.2"}});
    auto r = call("PUT", "/records/" + second["id"].get<std::string>(),
                  json{{"name", "api.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"ttl", 5}}.dump());
    EXPECT_EQ(r.status, 409);
    EXPECT_FALSE(error_of(r).empty());

    json a = post({{"name", "alias.test"}, {"type", "CNAME"}, {"target", "a.test"}, {"owner", "x"}});
    post({{"name", "alias.test"}, {"type", "CNAME"}, {"target", "a.test"}, {"owner", "y"}});
    r = call("PUT", "/records/" + a["id"].get<std::string>(),
             json{{"name", "alias.test"}, {"type", "CNAME"}, {"target", "b.test"}, {"owner", "x"}}.dump());
    EXPECT_EQ(r.status, 409);
}

// --- PUT /records (replace a record set) ---

TEST_F(ApiTest, PutReplacesTheRecordSet) {
    json old = post(json::array({{{"name", "api.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"owner", "a"}},
                                 {{"name", "api.test"}, {"type", "A"}, {"address", "192.0.2.2"}, {"owner", "b"}},
                                 {{"name", "api.test"}, {"type", "TXT"}, {"text", "keep"}}}));

    auto r = call("PUT", "/records?name=API.test&type=a",
                  json::array({{{"name", "api.test"}, {"type", "A"}, {"address", "192.0.2.3"}, {"owner", "c"}},
                               {{"name", "Api.Test."}, {"type", "a"}, {"address", "192.0.2.3"}, {"owner", "c"}},
                               {{"name", "api.test"}, {"type", "A"}, {"address", "192.0.2.4"}}})
                      .dump());
    ASSERT_EQ(r.status, 200) << r.body_text();
    ASSERT_TRUE(r.body && r.body->is_array());
    ASSERT_EQ(r.body->size(), 2u);
    EXPECT_EQ((*r.body)[0]["address"], "192.0.2.3");
    EXPECT_EQ((*r.body)[0]["owner"], "c");
    EXPECT_EQ((*r.body)[1]["address"], "192.0.2.4");
    EXPECT_FALSE((*r.body)[1].contains("owner"));
    for (const auto& record : *r.body) {
        for (const auto& o : old) {
            EXPECT_NE(record["id"], o["id"]);
        }
    }

    auto list = call("GET", "/records?name=api.test");
    ASSERT_TRUE(list.body);
    EXPECT_EQ(list.body->size(), 3u);
}

TEST_F(ApiTest, PutEmptyArrayDeletesTheSet) {
    post({{"name", "api.test"}, {"type", "A"}, {"address", "192.0.2.1"}});
    auto r = call("PUT", "/records?name=api.test&type=A", "[]");
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, json::array());
    EXPECT_TRUE(store_.list().empty());
}

TEST_F(ApiTest, PutNeedsNameAndTypeOnly) {
    const std::string body = "[]";
    for (const char* target : {"/records", "/records?name=api.test", "/records?type=A",
                               "/records?name=api.test&type=A&owner=x", "/records?name=api.test&type=A&all=true",
                               "/records?name=api.test&type=BOGUS", "/records?name=api.test&name=b.test&type=A"}) {
        auto r = call("PUT", target, body);
        EXPECT_EQ(r.status, 400) << target;
        EXPECT_FALSE(error_of(r).empty()) << target;
    }
}

TEST_F(ApiTest, PutRejectsBadBodiesAndChangesNothing) {
    post({{"name", "api.test"}, {"type", "A"}, {"address", "192.0.2.1"}});
    const std::string target = "/records?name=api.test&type=A";
    for (const std::string& body : {std::string("nope"),
                                   std::string(R"({"name":"api.test","type":"A","address":"192.0.2.2"})"),
                                   std::string(R"([{"name":"api.test","type":"A"}])"),
                                   std::string(R"([{"name":"web.test","type":"A","address":"192.0.2.2"}])"),
                                   std::string(R"([{"name":"api.test","type":"TXT","text":"t"}])")}) {
        auto r = call("PUT", target, body);
        EXPECT_EQ(r.status, 400) << body;
        EXPECT_FALSE(error_of(r).empty()) << body;
    }
    auto listed = store_.list();
    ASSERT_EQ(listed.size(), 1u);
    EXPECT_EQ(listed[0].data, RecordData(*Ipv4Address::parse("192.0.2.1")));
}

TEST_F(ApiTest, PutCnameConflictGets409) {
    post({{"name", "api.test"}, {"type", "A"}, {"address", "192.0.2.1"}});
    auto r = call("PUT", "/records?name=api.test&type=CNAME",
                  R"([{"name":"api.test","type":"CNAME","target":"web.test"}])");
    EXPECT_EQ(r.status, 409);
    EXPECT_FALSE(error_of(r).empty());
    EXPECT_EQ(store_.list().size(), 1u);
}

// --- /queries ---

namespace {

class ApiQueriesTest : public ::testing::Test {
protected:
    ApiQueriesTest()
        : store_(std::move(*RecordStore::open(":memory:"))), log_(10),
          api_(store_, std::string("key"), {}, &log_) {}

    ApiResponse call(std::string method, std::string target, bool auth = true) {
        auto r = req(std::move(method), std::move(target));
        if (auth) {
            r.headers.emplace_back("Authorization", "Bearer key");
        }
        return api_.handle(r);
    }

    void add(std::string name, std::uint16_t type, Rcode rcode = Rcode::noerror,
             std::size_t answers = 0) {
        QueryLogEntry e;
        e.time = std::chrono::sys_days{std::chrono::December / 8 / 2026} + std::chrono::hours(10) +
                 std::chrono::minutes(15) + std::chrono::milliseconds(30'123);
        e.client = "172.17.0.3:41234";
        e.name = std::move(name);
        e.type = type;
        e.rcode = rcode;
        e.answers = answers;
        log_.record(std::move(e));
    }

    std::vector<std::uint64_t> seqs(const ApiResponse& r) {
        std::vector<std::uint64_t> result;
        EXPECT_EQ(r.status, 200) << r.body_text();
        for (const auto& e : r.body.value_or(json::array())) {
            result.push_back(e.at("seq").get<std::uint64_t>());
        }
        return result;
    }

    RecordStore store_;
    QueryLogBuffer log_;
    Api api_;
};

} // namespace

TEST_F(ApiQueriesTest, ListsEntriesInTheSpecShape) {
    add("api.test", 1, Rcode::noerror, 1);
    auto r = call("GET", "/queries");
    ASSERT_EQ(r.status, 200) << r.body_text();
    EXPECT_EQ(r.header("Content-Type"), "application/json");
    EXPECT_EQ(r.body, json::parse(R"([{
        "seq": 1,
        "time": "2026-12-08T10:15:30.123Z",
        "client": "172.17.0.3:41234",
        "proto": "udp",
        "name": "api.test",
        "type": "A",
        "rcode": "NOERROR",
        "answers": 1,
        "source": "local"
    }])"));
}

TEST_F(ApiQueriesTest, OmitsNameAndTypeWithoutAQuestion) {
    QueryLogEntry e;
    e.client = "[::1]:5000";
    e.transport = Transport::tcp;
    e.rcode = Rcode::formerr;
    log_.record(e);
    auto r = call("GET", "/queries");
    ASSERT_EQ(r.status, 200);
    ASSERT_EQ(r.body->size(), 1u);
    const auto& entry = (*r.body)[0];
    EXPECT_FALSE(entry.contains("name"));
    EXPECT_FALSE(entry.contains("type"));
    EXPECT_EQ(entry["proto"], "tcp");
    EXPECT_EQ(entry["rcode"], "FORMERR");
}

TEST_F(ApiQueriesTest, Filters) {
    add("api.test", 1);   // 1
    add("api.test", 28);  // 2
    add("other.test", 1); // 3
    add("api.test", 65);  // 4
    add("api.test", 99);  // 5
    using V = std::vector<std::uint64_t>;
    EXPECT_EQ(seqs(call("GET", "/queries?name=API.Test.")), (V{1, 2, 4, 5}));
    EXPECT_EQ(seqs(call("GET", "/queries?type=a")), (V{1, 3}));
    EXPECT_EQ(seqs(call("GET", "/queries?type=AAAA&name=api.test")), (V{2}));
    EXPECT_EQ(seqs(call("GET", "/queries?type=HTTPS")), (V{4}));
    EXPECT_EQ(seqs(call("GET", "/queries?type=TYPE65")), (V{4}));
    EXPECT_EQ(seqs(call("GET", "/queries?type=TYPE99")), (V{5}));
    EXPECT_EQ(seqs(call("GET", "/queries?after=3")), (V{4, 5}));
    EXPECT_EQ(seqs(call("GET", "/queries?after=0&type=A")), (V{1, 3}));
    EXPECT_EQ(seqs(call("GET", "/queries?after=5")), (V{}));
}

TEST_F(ApiQueriesTest, BadFiltersGet400) {
    for (const char* target :
         {"/queries?type=BOGUS", "/queries?after=x", "/queries?after=-1", "/queries?after=",
          "/queries?name=", "/queries?owner=x", "/queries?name=a&name=b", "/queries?%zz"}) {
        auto r = call("GET", target);
        EXPECT_EQ(r.status, 400) << target;
        EXPECT_FALSE(error_of(r).empty()) << target;
    }
}

TEST_F(ApiQueriesTest, DeleteEmptiesTheLogAndSequenceContinues) {
    add("a.test", 1);
    add("b.test", 1);
    auto r = call("DELETE", "/queries");
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, (json{{"deleted", 2}}));
    EXPECT_EQ(seqs(call("GET", "/queries")), (std::vector<std::uint64_t>{}));
    add("c.test", 1);
    EXPECT_EQ(seqs(call("GET", "/queries")), (std::vector<std::uint64_t>{3}));
}

TEST_F(ApiQueriesTest, NeedsTheApiKey) {
    EXPECT_EQ(call("GET", "/queries", false).status, 401);
    EXPECT_EQ(call("DELETE", "/queries", false).status, 401);
}

TEST_F(ApiQueriesTest, OtherMethodsGet405) {
    EXPECT_EQ(call("POST", "/queries").status, 405);
    EXPECT_EQ(call("PUT", "/queries").status, 405);
    EXPECT_EQ(call("GET", "/queries/1").status, 404);
}

TEST(ApiQueries, Get404WhenTheLogIsDisabled) {
    auto store = std::move(*RecordStore::open(":memory:"));
    Api api(store, std::nullopt);
    EXPECT_EQ(api.handle(req("GET", "/queries")).status, 404);
    EXPECT_EQ(api.handle(req("DELETE", "/queries")).status, 404);
}

// --- zones (v2 spec §4.3) ---

TEST_F(ApiTest, PutZoneCreatesThenReportsExisting) {
    auto created = call("PUT", "/zones/Example.TEST.");
    EXPECT_EQ(created.status, 201) << created.body_text();
    EXPECT_EQ(created.body, (json{{"name", "example.test"}, {"source", "api"}}));
    EXPECT_EQ(created.header("Content-Type"), "application/json");

    auto again = call("PUT", "/zones/example.test");
    EXPECT_EQ(again.status, 200);
    EXPECT_EQ(again.body, (json{{"name", "example.test"}, {"source", "api"}}));
    EXPECT_EQ(store_.zones().find(*DomainName::parse("example.test")), ZoneSource::api);
}

TEST_F(ApiTest, PutZoneIgnoresTheBody) {
    EXPECT_EQ(call("PUT", "/zones/a.test", "not json").status, 201);
}

TEST_F(ApiTest, PutZoneRejectsInvalidNames) {
    EXPECT_EQ(call("PUT", "/zones/*.test").status, 400);
    EXPECT_EQ(call("PUT", "/zones/.").status, 400);
    EXPECT_EQ(call("PUT", "/zones/a..test").status, 400);
    EXPECT_EQ(call("PUT", "/zones/bad%zz").status, 400);
    EXPECT_FALSE(error_of(call("PUT", "/zones/bad%20name.test")).empty());
    EXPECT_TRUE(store_.zones().empty());
}

TEST_F(ApiTest, PutZoneAcceptsPercentEscapes) {
    auto r = call("PUT", "/zones/my%2Dzone.test");
    EXPECT_EQ(r.status, 201) << r.body_text();
    EXPECT_EQ(r.body, (json{{"name", "my-zone.test"}, {"source", "api"}}));
}

TEST_F(ApiTest, GetZonesListsEveryZoneByName) {
    auto empty = call("GET", "/zones");
    EXPECT_EQ(empty.status, 200);
    EXPECT_EQ(empty.body, json::array());

    call("PUT", "/zones/b.test");
    call("PUT", "/zones/a.test");
    auto r = call("GET", "/zones");
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, (json{{{"name", "a.test"}, {"source", "api"}}, {{"name", "b.test"}, {"source", "api"}}}));
}

TEST_F(ApiTest, DeleteZone) {
    call("PUT", "/zones/a.test");
    post({{"name", "www.a.test"}, {"type", "A"}, {"address", "192.0.2.1"}});

    auto r = call("DELETE", "/zones/A.test");
    EXPECT_EQ(r.status, 204);
    EXPECT_FALSE(r.body);
    EXPECT_TRUE(store_.zones().empty());
    // Deleting a zone leaves its records (v2 spec §4.1).
    EXPECT_EQ(store_.list().size(), 1u);

    EXPECT_EQ(call("DELETE", "/zones/a.test").status, 404);
    EXPECT_EQ(call("DELETE", "/zones/*.test").status, 400);
}

TEST_F(ApiTest, ZoneMethodsAndPaths) {
    EXPECT_EQ(call("POST", "/zones").status, 405);
    EXPECT_EQ(call("PUT", "/zones").status, 405);
    EXPECT_EQ(call("DELETE", "/zones").status, 405);
    EXPECT_EQ(call("GET", "/zones/a.test").status, 405);
    EXPECT_EQ(call("POST", "/zones/a.test").status, 405);
    EXPECT_EQ(call("PUT", "/zones/").status, 404);
    EXPECT_EQ(call("PUT", "/zones/a.test/x").status, 404);
}

TEST(ApiZones, ConfigZonesAreListedAndCannotBeDeleted) {
    const DomainName config_zones[] = {*DomainName::parse("internal")};
    auto store = std::move(*RecordStore::open(":memory:", config_zones));
    Api api(store, std::nullopt);

    auto put = api.handle(req("PUT", "/zones/internal"));
    EXPECT_EQ(put.status, 200);
    EXPECT_EQ(put.body, (json{{"name", "internal"}, {"source", "config"}}));

    auto del = api.handle(req("DELETE", "/zones/internal"));
    EXPECT_EQ(del.status, 409);
    EXPECT_TRUE(del.body && del.body->contains("error"));

    api.handle(req("PUT", "/zones/api.test"));
    EXPECT_EQ(api.handle(req("GET", "/zones")).body,
              (json{{{"name", "api.test"}, {"source", "api"}}, {{"name", "internal"}, {"source", "config"}}}));
}

TEST_F(ApiAuthTest, ZonesNeedTheKey) {
    EXPECT_EQ(call("/zones", std::nullopt).status, 401);
    EXPECT_EQ(call("/zones", "Bearer s3cret").status, 200);
    auto put = req("PUT", "/zones/a.test");
    EXPECT_EQ(api_.handle(put).status, 401);
}

// --- /cache ---

namespace {

class ApiCacheTest : public ::testing::Test {
protected:
    ApiCacheTest()
        : store_(std::move(*RecordStore::open(":memory:"))),
          cache_(100, 300, [this] { return time_; }), api_(store_, [this] {
              Api::Options options;
              options.api_key = "key";
              options.cache = &cache_;
              return options;
          }()) {}

    ApiResponse call(std::string method, std::string target, bool auth = true) {
        auto r = req(std::move(method), std::move(target));
        if (auth) {
            r.headers.emplace_back("Authorization", "Bearer key");
        }
        return api_.handle(r);
    }

    // Caches a positive answer with one A record for `name` and `type`.
    void store(const std::string& name, std::uint16_t type, std::uint32_t ttl = 300) {
        Question question{WireName{split(name)}, type};
        UpstreamReply reply;
        reply.header.qr = true;
        ResourceRecord record{question.name, ttl, OpaqueData{type, class_in, {}}};
        if (type == 1) {
            std::get<OpaqueData>(record.data).rdata = {192, 0, 2, 1};
        }
        reply.answers = {record};
        ASSERT_TRUE(cache_.store(question, reply));
    }

    static std::vector<std::string> split(const std::string& name) {
        std::vector<std::string> labels;
        std::size_t start = 0;
        while (true) {
            auto dot = name.find('.', start);
            labels.push_back(name.substr(start, dot - start));
            if (dot == std::string::npos) {
                return labels;
            }
            start = dot + 1;
        }
    }

    std::vector<std::string> listed(const std::string& target) {
        auto r = call("GET", target);
        EXPECT_EQ(r.status, 200) << r.body_text();
        std::vector<std::string> result;
        for (const auto& answer : r.body.value_or(json::array())) {
            result.push_back(answer.at("name").get<std::string>() + " " + answer.at("type").get<std::string>());
        }
        return result;
    }

    Cache::Time time_{std::chrono::steady_clock::time_point{} + std::chrono::hours(1000),
                      std::chrono::sys_days{std::chrono::December / 9 / 2026} + std::chrono::hours(10) +
                          std::chrono::minutes(15) + std::chrono::milliseconds(30'123)};
    RecordStore store_;
    Cache cache_;
    Api api_;
};

} // namespace

TEST_F(ApiCacheTest, ListsCachedAnswersInTheSpecShape) {
    store("Example.com", 1);
    time_.steady += std::chrono::seconds(88);
    auto r = call("GET", "/cache");
    ASSERT_EQ(r.status, 200) << r.body_text();
    EXPECT_EQ(r.header("Content-Type"), "application/json");
    EXPECT_EQ(r.body, json::parse(R"([{
        "name": "example.com",
        "type": "A",
        "rcode": "NOERROR",
        "records": [{"name": "example.com", "type": "A", "ttl": 300, "address": "192.0.2.1"}],
        "ttl": 300,
        "remaining": 212,
        "cached": "2026-12-09T10:15:30.123Z"
    }])"));
}

TEST_F(ApiCacheTest, FiltersByNormalisedNameAndType) {
    store("a.test", 1);
    store("a.test", 99);
    store("b.test", 1);
    EXPECT_EQ(listed("/cache"), (std::vector<std::string>{"a.test A", "a.test TYPE99", "b.test A"}));
    EXPECT_EQ(listed("/cache?name=A.Test."), (std::vector<std::string>{"a.test A", "a.test TYPE99"}));
    EXPECT_EQ(listed("/cache?type=a"), (std::vector<std::string>{"a.test A", "b.test A"}));
    EXPECT_EQ(listed("/cache?type=TYPE99"), (std::vector<std::string>{"a.test TYPE99"}));
    EXPECT_EQ(listed("/cache?name=a.test&type=A"), (std::vector<std::string>{"a.test A"}));
    EXPECT_EQ(listed("/cache?name=c.test"), (std::vector<std::string>{}));
}

TEST_F(ApiCacheTest, RejectsBadFilters) {
    EXPECT_EQ(call("GET", "/cache?type=BOGUS").status, 400);
    EXPECT_EQ(call("GET", "/cache?name=").status, 400);
    EXPECT_EQ(call("GET", "/cache?owner=x").status, 400);
    EXPECT_EQ(call("GET", "/cache?name=a&name=b").status, 400);
    EXPECT_EQ(call("DELETE", "/cache?type=BOGUS").status, 400);
    EXPECT_EQ(call("GET", "/cache?name=%zz").status, 400);
}

TEST_F(ApiCacheTest, DeleteDropsMatchingAnswers) {
    store("a.test", 1);
    store("a.test", 28);
    store("b.test", 1);
    auto r = call("DELETE", "/cache?name=a.test&type=AAAA");
    ASSERT_EQ(r.status, 200) << r.body_text();
    EXPECT_EQ(r.body, (json{{"deleted", 1}}));
    EXPECT_EQ(listed("/cache"), (std::vector<std::string>{"a.test A", "b.test A"}));

    r = call("DELETE", "/cache");
    EXPECT_EQ(r.body, (json{{"deleted", 2}}));
    EXPECT_EQ(listed("/cache"), (std::vector<std::string>{}));
    EXPECT_EQ(cache_.size(), 0u);
}

TEST_F(ApiCacheTest, OmitsExpiredAnswers) {
    store("a.test", 1, 10);
    store("b.test", 1, 100);
    time_.steady += std::chrono::seconds(10);
    EXPECT_EQ(listed("/cache"), (std::vector<std::string>{"b.test A"}));
}

TEST_F(ApiCacheTest, NeedsTheKeyAndAllowsOnlyGetAndDelete) {
    EXPECT_EQ(call("GET", "/cache", false).status, 401);
    EXPECT_EQ(call("DELETE", "/cache", false).status, 401);
    EXPECT_EQ(call("POST", "/cache").status, 405);
    EXPECT_EQ(call("PUT", "/cache").status, 405);
}

TEST(ApiCache, IsNotFoundWhenTheCacheIsDisabled) {
    auto store = std::move(*RecordStore::open(":memory:"));
    Api api(store, std::nullopt);
    EXPECT_EQ(api.handle(req("GET", "/cache")).status, 404);
    EXPECT_EQ(api.handle(req("DELETE", "/cache")).status, 404);
}

// --- faults (v4 spec §2.3) ---

namespace {

class ApiFaultsTest : public ::testing::Test {
protected:
    ApiFaultsTest()
        : store_(std::move(*RecordStore::open(":memory:"))), api_(store_, [this] {
              Api::Options options;
              options.faults = &faults_;
              return options;
          }()) {}

    ApiResponse call(std::string method, std::string target, std::string body = {}) {
        return api_.handle(req(std::move(method), std::move(target), std::move(body)));
    }

    json post(const json& body) {
        auto r = call("POST", "/faults", body.dump());
        EXPECT_EQ(r.status, 201) << r.body_text();
        return r.body.value_or(json());
    }

    RecordStore store_;
    FaultSet faults_;
    Api api_;
};

} // namespace

TEST(ApiFaults, NotFoundWithoutAFaultSet) {
    auto store = std::move(*RecordStore::open(":memory:"));
    Api api(store, std::nullopt);
    EXPECT_EQ(api.handle(req("GET", "/faults")).status, 404);
}

TEST_F(ApiFaultsTest, PostListAndDeleteOne) {
    const json added = post({{"name", "mail.test"}, {"type", "MX"}, {"action", "servfail"}, {"owner", "remailer"}});
    EXPECT_EQ(added, (json{{"id", "1"}, {"name", "mail.test"}, {"type", "MX"}, {"action", "servfail"},
                           {"owner", "remailer"}}));
    EXPECT_EQ(faults_.match(WireName{{"mail", "test"}}, 15), FaultAction::servfail);

    auto listed = call("GET", "/faults");
    EXPECT_EQ(listed.status, 200);
    EXPECT_EQ(*listed.body, json::array({added}));

    EXPECT_EQ(call("DELETE", "/faults/1").status, 204);
    EXPECT_EQ(call("DELETE", "/faults/1").status, 404);
    EXPECT_EQ(*call("GET", "/faults").body, json::array());
}

TEST_F(ApiFaultsTest, PostReplacesTheSameNameAndType) {
    post({{"name", "mail.test"}, {"action", "servfail"}});
    const json second = post({{"name", "MAIL.test"}, {"action", "drop"}});
    EXPECT_EQ(*call("GET", "/faults").body, json::array({second}));
}

TEST_F(ApiFaultsTest, PutReplacesAFaultKeepingItsId) {
    post({{"name", "mail.test"}, {"type", "MX"}, {"action", "servfail"}});
    auto other = post({{"name", "other.test"}, {"action", "drop"}});
    auto r = call("PUT", "/faults/1", R"({"name": "web.test", "action": "drop", "owner": "ci"})");
    ASSERT_EQ(r.status, 200) << r.body_text();
    const json updated = {{"id", "1"}, {"name", "web.test"}, {"action", "drop"}, {"owner", "ci"}};
    EXPECT_EQ(*r.body, updated);
    EXPECT_EQ(*call("GET", "/faults").body, json::array({other, updated}));

    auto conflict = call("PUT", "/faults/1", R"({"name": "other.test", "action": "servfail"})");
    EXPECT_EQ(conflict.status, 409);
    EXPECT_EQ((*conflict.body)["error"], "another fault has this name and type");
    EXPECT_EQ(call("PUT", "/faults/9", R"({"name": "a.test", "action": "drop"})").status, 404);
    EXPECT_EQ(call("PUT", "/faults/1", R"({"name": "a.test", "action": "refuse"})").status, 400);
    EXPECT_EQ(call("PUT", "/faults/1", "[]").status, 400);
    EXPECT_EQ(*call("GET", "/faults").body, json::array({other, updated}));
}

TEST_F(ApiFaultsTest, ListsAndDeletesByOwner) {
    post({{"name", "a.test"}, {"action", "drop"}, {"owner", "remailer"}});
    post({{"name", "b.test"}, {"action", "drop"}, {"owner", "other"}});
    post({{"name", "c.test"}, {"action", "drop"}});
    EXPECT_EQ(call("GET", "/faults?owner=remailer").body->size(), 1u);

    auto deleted = call("DELETE", "/faults?owner=remailer");
    EXPECT_EQ(deleted.status, 200);
    EXPECT_EQ(*deleted.body, (json{{"deleted", 1}}));
    EXPECT_EQ(*call("DELETE", "/faults?all=true").body, (json{{"deleted", 2}}));
    EXPECT_EQ(faults_.size(), 0u);
}

TEST_F(ApiFaultsTest, RejectsBadRequests) {
    EXPECT_EQ(call("POST", "/faults", "{").status, 400);
    EXPECT_EQ(call("POST", "/faults", "[]").status, 400);
    auto bad_action = call("POST", "/faults", R"({"name": "a.test", "action": "refuse"})");
    EXPECT_EQ(bad_action.status, 400);
    EXPECT_NE(error_of(bad_action).find("action"), std::string::npos);
    EXPECT_EQ(call("DELETE", "/faults").status, 400);
    EXPECT_EQ(call("DELETE", "/faults?owner=a&all=true").status, 400);
    EXPECT_EQ(call("DELETE", "/faults?all=yes").status, 400);
    EXPECT_EQ(call("GET", "/faults?all=true").status, 400);
    EXPECT_EQ(call("GET", "/faults?name=a.test").status, 400);
    EXPECT_EQ(call("PUT", "/faults").status, 405);
    EXPECT_EQ(call("GET", "/faults/1").status, 405);
    EXPECT_EQ(call("DELETE", "/faults/1/x").status, 404);
    EXPECT_EQ(faults_.size(), 0u);
}

TEST(ApiQueryLog, ADroppedQueryHasANullRcode) {
    QueryLogEntry entry;
    entry.name = "mail.test";
    entry.type = 15;
    entry.rcode = Rcode::servfail;
    entry.source = QuerySource::fault;
    EXPECT_EQ(query_log_entry_to_json(entry)["rcode"], "SERVFAIL");
    EXPECT_EQ(query_log_entry_to_json(entry)["source"], "fault");
    entry.dropped = true;
    EXPECT_TRUE(query_log_entry_to_json(entry)["rcode"].is_null());
}
