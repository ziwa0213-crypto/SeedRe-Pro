#include "tiny_test.h"
#include "common/json_mini.h"

using seedrecover::json_mini::Json;

TEST(json_mini_parses_nested_values)
{
    Json root;
    std::string error;
    CHECK(seedrecover::json_mini::Parse(
        "{\"schema\":1,\"ok\":true,\"name\":\"a\\n\\u4e2d\",\"items\":[null,2]}",
        root, &error));
    CHECK(root.type == Json::Object);
    CHECK(root.get("schema") && root.get("schema")->type == Json::Number);
    CHECK_EQ((int)root.get("schema")->number, 1);
    CHECK(root.get("ok") && root.get("ok")->boolean);
    CHECK(root.get("name") && root.get("name")->string.find('\n') != std::string::npos);
    CHECK(root.get("items") && root.get("items")->array.size() == 2);
    CHECK(root.get("missing") == nullptr);
}

TEST(json_mini_rejects_bad_documents)
{
    Json root;
    CHECK(!seedrecover::json_mini::Parse("{", root));
    CHECK(!seedrecover::json_mini::Parse("{} trailing", root));
    CHECK(!seedrecover::json_mini::Parse("\"unterminated", root));
}

TEST(json_mini_roundtrips_serialization)
{
    Json root;
    CHECK(seedrecover::json_mini::Parse("{\"a\":\"x\\ny\",\"b\":[true,2,null]}", root));
    const std::string text = seedrecover::json_mini::Serialize(root);
    Json parsed;
    CHECK(seedrecover::json_mini::Parse(text, parsed));
    CHECK_EQ(parsed.get("a")->string, std::string("x\ny"));
    CHECK(parsed.get("b")->array[0].boolean);
    CHECK_EQ((int)parsed.get("b")->array[1].number, 2);
}
