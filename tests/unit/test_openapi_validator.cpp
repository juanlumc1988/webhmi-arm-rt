// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// The validator is the judge of the API's contract, so it is tested as the thing
// it is: that it accepts what it should, and, above all, that it rejects what it
// should. One that accepted everything would make the contract tests pass for
// ever.

#include "openapi_validator.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

using webhmi::testing_support::Json;
using webhmi::testing_support::OpenApiValidator;

namespace {

OpenApiValidator with(const char* components = "{}") {
    Json doc;
    doc["components"] = Json::parse(components);
    return OpenApiValidator(doc);
}

std::vector<std::string> check(const char* schema, const char* value,
                               const char* components = "{}") {
    return with(components).validate(Json::parse(schema), Json::parse(value));
}

}  // namespace

TEST(OpenApiValidator, ScalarTypesAreToldApart) {
    EXPECT_TRUE(check(R"({"type":"string"})", R"("x")").empty());
    EXPECT_TRUE(check(R"({"type":"integer"})", "5").empty());
    EXPECT_TRUE(check(R"({"type":"number"})", "5").empty()) << "an integer is a number";
    EXPECT_TRUE(check(R"({"type":"number"})", "5.5").empty());
    EXPECT_TRUE(check(R"({"type":"boolean"})", "true").empty());

    EXPECT_FALSE(check(R"({"type":"string"})", "5").empty());
    EXPECT_FALSE(check(R"({"type":"integer"})", "5.5").empty()) << "a fraction is not an integer";
    EXPECT_FALSE(check(R"({"type":"integer"})", R"("5")").empty()) << "a string is not a number";
    EXPECT_FALSE(check(R"({"type":"boolean"})", "1").empty());
    EXPECT_FALSE(check(R"({"type":"object"})", "[]").empty());
    EXPECT_FALSE(check(R"({"type":"array"})", "{}").empty());
    EXPECT_FALSE(check(R"({"type":"string"})", "null").empty()) << "null only if nullable";
}

TEST(OpenApiValidator, NullableAllowsNullAndOnlyNull) {
    EXPECT_TRUE(check(R"({"type":"integer","nullable":true})", "null").empty());
    EXPECT_TRUE(check(R"({"type":"integer","nullable":true})", "3").empty());
    EXPECT_FALSE(check(R"({"type":"integer","nullable":true})", R"("x")").empty());
    EXPECT_FALSE(check(R"({"type":"integer","nullable":false})", "null").empty());
}

TEST(OpenApiValidator, RequiredAndAdditionalPropertiesAreEnforced) {
    const char* schema = R"({"type":"object","required":["a","b"],"additionalProperties":false,
                             "properties":{"a":{"type":"integer"},"b":{"type":"string"}}})";
    EXPECT_TRUE(check(schema, R"({"a":1,"b":"x"})").empty());

    const auto missing = check(schema, R"({"a":1})");
    ASSERT_EQ(missing.size(), 1U);
    EXPECT_NE(missing[0].find("missing required 'b'"), std::string::npos) << missing[0];

    const auto extra = check(schema, R"({"a":1,"b":"x","c":2})");
    ASSERT_EQ(extra.size(), 1U);
    EXPECT_NE(extra[0].find("'c' is not described"), std::string::npos) << extra[0];

    EXPECT_FALSE(check(schema, R"({"a":"one","b":"x"})").empty()) << "a wrong type inside";
}

TEST(OpenApiValidator, ExtraPropertiesAreAllowedWhenTheSchemaDoesNotForbidThemOrNamesAType) {
    EXPECT_TRUE(
        check(R"({"type":"object","properties":{"a":{"type":"integer"}}})", R"({"a":1,"z":"free"})")
            .empty())
        << "OpenAPI's default is that extras are allowed";
    const char* typed = R"({"type":"object","additionalProperties":{"type":"integer"}})";
    EXPECT_TRUE(check(typed, R"({"x":1,"y":2})").empty());
    EXPECT_FALSE(check(typed, R"({"x":1,"y":"two"})").empty());
}

TEST(OpenApiValidator, EnumsMinimaAndMaximaAreEnforcedAtTheirEdges) {
    EXPECT_TRUE(check(R"({"type":"string","enum":["a","b"]})", R"("b")").empty());
    EXPECT_FALSE(check(R"({"type":"string","enum":["a","b"]})", R"("c")").empty());

    const char* bounded = R"({"type":"integer","minimum":1,"maximum":3})";
    for (const char* ok : {"1", "2", "3"}) {
        EXPECT_TRUE(check(bounded, ok).empty()) << ok;
    }
    for (const char* bad : {"0", "4", "-1", "18446744073709551615"}) {
        EXPECT_FALSE(check(bounded, bad).empty()) << bad;
    }
    EXPECT_TRUE(check(R"({"type":"number","minimum":0})", "0.0").empty());
    EXPECT_FALSE(check(R"({"type":"number","minimum":0})", "-0.001").empty());
}

TEST(OpenApiValidator, HugeUnsignedValuesAreComparedExactly) {
    EXPECT_TRUE(check(R"({"type":"integer","minimum":0})", "18446744073709551615").empty());
    EXPECT_FALSE(
        check(R"({"type":"integer","maximum":9007199254740992})", "9007199254740993").empty())
        << "above 2^53, where a double would call them equal";
}

TEST(OpenApiValidator, ArraysCheckEveryItemAndTheirLength) {
    const char* schema = R"({"type":"array","minItems":1,"maxItems":2,"items":{"type":"integer"}})";
    EXPECT_TRUE(check(schema, "[1]").empty());
    EXPECT_TRUE(check(schema, "[1,2]").empty());
    EXPECT_FALSE(check(schema, "[]").empty());
    EXPECT_FALSE(check(schema, "[1,2,3]").empty());
    const auto bad = check(schema, R"([1,"x"])");
    ASSERT_EQ(bad.size(), 1U);
    EXPECT_NE(bad[0].find("[1]"), std::string::npos) << "the report says which item: " << bad[0];
}

TEST(OpenApiValidator, StringLengthsAreEnforced) {
    const char* schema = R"({"type":"string","minLength":2,"maxLength":3})";
    EXPECT_TRUE(check(schema, R"("ab")").empty());
    EXPECT_TRUE(check(schema, R"("abc")").empty());
    EXPECT_FALSE(check(schema, R"("a")").empty());
    EXPECT_FALSE(check(schema, R"("abcd")").empty());
}

TEST(OpenApiValidator, FollowsReferencesAndSaysWhereAProblemIs) {
    const char* components = R"({"schemas":{"Inner":{"type":"object","required":["n"],
                                 "properties":{"n":{"type":"integer"}}}}})";
    const char* schema =
        R"({"type":"object","properties":{"in":{"$ref":"#/components/schemas/Inner"}}})";
    EXPECT_TRUE(check(schema, R"({"in":{"n":1}})", components).empty());
    const auto bad = check(schema, R"({"in":{"n":"x"}})", components);
    ASSERT_EQ(bad.size(), 1U);
    EXPECT_NE(bad[0].find("$.in.n"), std::string::npos)
        << "the path through the reference: " << bad[0];
    EXPECT_FALSE(check(schema, R"({"in":{}})", components).empty());
}

TEST(OpenApiValidator, AReferenceThatDoesNotResolveIsAProblemNotASilentPass) {
    EXPECT_FALSE(check(R"({"$ref":"#/components/schemas/Missing"})", "1").empty());
    EXPECT_FALSE(check(R"({"$ref":"http://elsewhere/x.json"})", "1").empty())
        << "only local references";
}

TEST(OpenApiValidator, AnnotationsAreIgnored) {
    const char* schema =
        R"({"type":"integer","description":"d","title":"t","example":1,"default":0,"format":"int64",
            "readOnly":true,"deprecated":false})";
    EXPECT_TRUE(check(schema, "5").empty());
    EXPECT_TRUE(with().unsupported(Json::parse(schema)).empty());
}

// The reason the validator names what it does not understand: a schema that used
// `pattern` or `oneOf` would otherwise be checked against nothing.
TEST(OpenApiValidator, RefusesKeywordsOutsideItsSubset) {
    for (const char* keyword : {"pattern", "oneOf", "anyOf", "allOf", "not", "uniqueItems",
                                "multipleOf", "exclusiveMinimum", "patternProperties"}) {
        Json schema         = Json::parse(R"({"type":"string"})");
        schema[keyword]     = Json::parse("1");
        const auto problems = with().unsupported(schema);
        ASSERT_EQ(problems.size(), 1U) << keyword;
        EXPECT_NE(problems[0].find(keyword), std::string::npos) << problems[0];
    }
}

TEST(OpenApiValidator, FindsAnUnsupportedKeywordDeepInsideAndBehindAReference) {
    const char* components =
        R"({"schemas":{"Deep":{"type":"object","properties":{"x":{"type":"array",
            "items":{"type":"string","pattern":"^a"}}}}}})";
    const auto problems =
        with(components).unsupported(Json::parse(R"({"$ref":"#/components/schemas/Deep"})"));
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_NE(problems[0].find("pattern"), std::string::npos) << problems[0];
}

TEST(OpenApiValidator, FlagsSchemasThatWouldBeCheckedAgainstNothing) {
    EXPECT_FALSE(with().unsupported(Json::parse(R"({"properties":{}})")).empty()) << "no type";
    EXPECT_FALSE(with().unsupported(Json::parse("[]")).empty()) << "not an object";
    EXPECT_FALSE(
        with()
            .unsupported(Json::parse(R"({"$ref":"#/components/schemas/X","type":"string"})"))
            .empty())
        << "siblings of a $ref are ignored by OpenAPI, so they would be unchecked";
}

TEST(OpenApiValidator, ResolvesPointersIntoTheDocument) {
    const OpenApiValidator v = with(R"({"schemas":{"A":{"type":"string"}}})");
    EXPECT_EQ(v.resolve("#/components/schemas/A")["type"], "string");
    EXPECT_TRUE(v.resolve("#/components/schemas/Nope").is_null());
    EXPECT_TRUE(v.resolve("not-a-pointer").is_null());
}

TEST(OpenApiValidator, OneOfTakesExactlyOneOfTheSchemas) {
    const char* schema = R"({"oneOf":[{"type":"string","maxLength":3},{"type":"integer"}]})";
    EXPECT_TRUE(check(schema, R"("abc")").empty());
    EXPECT_TRUE(check(schema, "7").empty());
    EXPECT_FALSE(check(schema, R"("abcd")").empty()) << "a string, but not one of the short ones";
    EXPECT_FALSE(check(schema, "1.5").empty()) << "neither";
    EXPECT_FALSE(check(schema, "null").empty());
    // Two that both match are not "one of".
    EXPECT_FALSE(check(R"({"oneOf":[{"type":"integer"},{"type":"number"}]})", "3").empty());
    // Inside an object, under a name, and the problem says where.
    const auto issues = check(
        R"({"type":"object","properties":{"id":{"oneOf":[{"type":"string"},{"type":"integer"}]}}})",
        R"({"id":true})");
    ASSERT_EQ(issues.size(), 1U);
    EXPECT_NE(issues[0].find("$.id"), std::string::npos) << issues[0];
}

TEST(OpenApiValidator, OneOfNeedsNoTypeButItsAlternativesDo) {
    EXPECT_TRUE(with().unsupported(Json::parse(R"({"oneOf":[{"type":"string"}]})")).empty());
    EXPECT_FALSE(with().unsupported(Json::parse(R"({"oneOf":[{"properties":{}}]})")).empty())
        << "an alternative with no type would be checked against nothing";
    EXPECT_FALSE(with().unsupported(Json::parse(R"({"oneOf":[]})")).empty());
    EXPECT_FALSE(with().unsupported(Json::parse(R"({"oneOf":"string"})")).empty());
}
