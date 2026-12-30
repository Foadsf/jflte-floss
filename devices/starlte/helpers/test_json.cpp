// SPDX-License-Identifier: Apache-2.0
// Uses JsonCpp the way the radio code does, through the library in LD_LIBRARY_PATH. Built with the public 1.0.0 headers:
// run against the stock library it also proves that Samsung's copy has the same layout. The two outputs must be equal.
#include <json/json.h>
#include <stdio.h>
int main() {
    const char *docs[] = {R"({"a":1,"b":[1,2,{"c":"x\u00e9\n"}],"d":-5000000000,"e":18446744073709551615,"f":1.5,"g":null,"h":true})",
                          "[]", "{", "{\"a\" 1}", "[1,2,", "\"text\"", "// note\n{\"k\": /* in */ \"v\"}", ""};
    printf("sizes %zu %zu %zu\n", sizeof(Json::Value), sizeof(Json::Reader), sizeof(Json::FastWriter));
    for (const char *d : docs) {
        Json::Value v; Json::Reader r; Json::FastWriter w; w.omitEndingLineFeed();
        bool ok = r.parse(std::string(d), v, false);
        printf("%d %s\n", ok, w.write(v).c_str());
        if (!ok || !v.isObject()) continue;
        printf("%d %d %u %d %d\n", v.isMember("b"), v.isMember("zz"), v.size(), v["a"].isInt64(), v["a"].isString());
        if (v.isMember("d")) printf("%lld %llu %s\n", (long long)v["d"].asInt64(), (unsigned long long)v["e"].asUInt64(), v["b"][2]["c"].asCString());
    }
    Json::Value list(Json::arrayValue), o(Json::objectValue);
    for (int i = 0; i < 40; i++) { Json::Value e(i); list.append(e); }
    o["list"] = list; o["text"] = "a long piece of text that does not fit into the string itself"; o["u"] = 7u; o["copy"] = o["list"];
    Json::Value copy(o); copy["list"][0] = Json::Value::null; Json::FastWriter w;
    printf("%s%s%d %d\n", w.write(o).c_str(), w.write(copy).c_str(), o != copy, o["copy"] != o["list"]);
}
