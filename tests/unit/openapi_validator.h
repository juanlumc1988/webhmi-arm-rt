// SPDX-License-Identifier: Apache-2.0
// Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
// real-time workloads.
//
// Test support: checks a JSON value against a schema of an OpenAPI 3.0 document,
// for the subset of JSON Schema the API's description uses.
//
// There is no OpenAPI validator in C++ light enough to run in every build of this
// project, including under qemu, and a dependency on a script would run in none
// of them. The subset is small, and what it does not know it refuses: a schema
// that uses a keyword outside it is reported, so the description cannot come to
// promise something the tests quietly stopped checking.
//
// Supported: $ref (to #/components/..., alone), oneOf (exactly one of the schemas matches, and then
// the schema needs no type of its own), type (object, array, string,
// integer, number, boolean), nullable, properties, required,
// additionalProperties (a boolean or a schema), items, enum, minimum, maximum,
// minItems, maxItems, minLength, maxLength. Annotations that say nothing about
// validity are accepted and ignored: description, title, example, default,
// format, readOnly, deprecated.

#ifndef WEBHMI_TESTS_OPENAPI_VALIDATOR_H
#define WEBHMI_TESTS_OPENAPI_VALIDATOR_H

#include <nlohmann/json.hpp>  // IWYU pragma: keep
#include <nlohmann/json_fwd.hpp>

#include <algorithm>
#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace webhmi {
namespace testing_support {

using Json = nlohmann::json;

class OpenApiValidator {
public:
    explicit OpenApiValidator(Json document) : doc_(std::move(document)) {}

    const Json& document() const { return doc_; }

    // The object a "#/components/..." reference points at. Null if it does not
    // resolve.
    Json resolve(const std::string& ref) const {
        if (ref.rfind("#/", 0) != 0) {
            return nullptr;
        }
        try {
            return doc_.at(Json::json_pointer(ref.substr(1)));
        } catch (const Json::exception&) {
            return nullptr;
        }
    }

    // What is wrong with `value` as an instance of `schema`; empty if nothing.
    std::vector<std::string> validate(const Json& schema, const Json& value,
                                      const std::string& where = "$") const {
        std::vector<std::string> problems;
        check(schema, value, where, &problems);
        return problems;
    }

    // Everything in `schema` (and in the schemas it refers to) that the validator
    // does not know how to check. Empty if the schema is fully understood.
    std::vector<std::string> unsupported(const Json& schema, const std::string& where = "$") const {
        std::vector<std::string> problems;
        std::set<std::string> visited;
        walk(schema, where, &visited, &problems);
        return problems;
    }

private:
    static const std::set<std::string>& annotations() {
        static const std::set<std::string> k = {"description", "title",    "example",   "default",
                                                "format",      "readOnly", "deprecated"};
        return k;
    }
    static const std::set<std::string>& keywords() {
        static const std::set<std::string> k = {
            "type",     "nullable",  "properties", "required", "additionalProperties",
            "items",    "enum",      "minimum",    "maximum",  "minItems",
            "maxItems", "minLength", "maxLength",  "oneOf"};
        return k;
    }

    void walk(const Json& schema, const std::string& where, std::set<std::string>* visited,
              std::vector<std::string>* out) const {
        if (!schema.is_object()) {
            out->push_back(where + ": a schema must be an object");
            return;
        }
        if (schema.contains("$ref")) {
            for (auto it = schema.begin(); it != schema.end(); ++it) {
                if (it.key() != "$ref" && annotations().count(it.key()) == 0) {
                    out->push_back(where + ": '" + it.key() +
                                   "' next to a $ref is ignored by OpenAPI");
                }
            }
            const std::string ref = schema["$ref"].get<std::string>();
            const Json target     = resolve(ref);
            if (target.is_null()) {
                out->push_back(where + ": $ref " + ref + " does not resolve");
            } else if (visited->insert(ref).second) {
                walk(target, ref, visited, out);
            }
            return;
        }
        for (auto it = schema.begin(); it != schema.end(); ++it) {
            const std::string& key = it.key();
            if (keywords().count(key) == 0 && annotations().count(key) == 0) {
                std::string problem = where;
                problem += ": unsupported keyword '";
                problem += key;
                problem += "'";
                out->push_back(std::move(problem));
            }
        }
        if (!schema.contains("type") && !schema.contains("oneOf")) {
            out->push_back(where + ": a schema needs a type");
        }
        if (schema.contains("oneOf")) {
            if (!schema["oneOf"].is_array() || schema["oneOf"].empty()) {
                out->push_back(where + ": oneOf is a list of schemas");
            } else {
                for (std::size_t i = 0; i < schema["oneOf"].size(); ++i) {
                    walk(schema["oneOf"][i], where + ".oneOf[" + std::to_string(i) + "]", visited,
                         out);
                }
            }
        }
        if (schema.contains("properties")) {
            for (auto it = schema["properties"].begin(); it != schema["properties"].end(); ++it) {
                walk(it.value(), where + "." + it.key(), visited, out);
            }
        }
        if (schema.contains("items")) {
            walk(schema["items"], where + "[]", visited, out);
        }
        if (schema.contains("additionalProperties") && schema["additionalProperties"].is_object()) {
            walk(schema["additionalProperties"], where + ".*", visited, out);
        }
    }

    static std::string type_name(const Json& v) {
        if (v.is_null()) {
            return "null";
        }
        return v.type_name();
    }

    void check(const Json& schema, const Json& value, const std::string& where,
               std::vector<std::string>* out) const {
        if (schema.contains("$ref")) {
            const Json target = resolve(schema["$ref"].get<std::string>());
            if (target.is_null()) {
                out->push_back(where + ": unresolved $ref");
                return;
            }
            check(target, value, where, out);
            return;
        }
        if (value.is_null() && schema.value("nullable", false)) {
            return;
        }
        if (schema.contains("oneOf")) {
            std::size_t matching = 0;
            for (const Json& alternative : schema["oneOf"]) {
                std::vector<std::string> unused;
                check(alternative, value, where, &unused);
                matching += unused.empty() ? 1U : 0U;
            }
            if (matching != 1) {
                out->push_back(where + ": matches " + std::to_string(matching) + " of the " +
                               std::to_string(schema["oneOf"].size()) +
                               " schemas of oneOf, and has to match exactly one");
            }
            if (!schema.contains("type")) {
                return;
            }
        }
        const std::string type = schema.value("type", std::string());
        bool type_ok           = false;
        if (type == "object") {
            type_ok = value.is_object();
        } else if (type == "array") {
            type_ok = value.is_array();
        } else if (type == "string") {
            type_ok = value.is_string();
        } else if (type == "integer") {
            type_ok = value.is_number_integer();
        } else if (type == "number") {
            type_ok = value.is_number();
        } else if (type == "boolean") {
            type_ok = value.is_boolean();
        }
        if (!type_ok) {
            out->push_back(where + ": expected " + type + ", got " + type_name(value));
            return;
        }

        if (schema.contains("enum")) {
            const auto& allowed = schema["enum"];
            if (std::find(allowed.begin(), allowed.end(), value) == allowed.end()) {
                out->push_back(where + ": " + value.dump() + " is not one of " + allowed.dump());
            }
        }
        if (value.is_number()) {
            if (schema.contains("minimum") && value < schema["minimum"]) {
                out->push_back(where + ": " + value.dump() + " is below " +
                               schema["minimum"].dump());
            }
            if (schema.contains("maximum") && value > schema["maximum"]) {
                out->push_back(where + ": " + value.dump() + " is above " +
                               schema["maximum"].dump());
            }
        }
        if (value.is_string()) {
            const std::size_t length = value.get<std::string>().size();
            if (schema.contains("minLength") && length < schema["minLength"].get<std::size_t>()) {
                out->push_back(where + ": string shorter than minLength");
            }
            if (schema.contains("maxLength") && length > schema["maxLength"].get<std::size_t>()) {
                out->push_back(where + ": string longer than maxLength");
            }
        }
        if (value.is_array()) {
            if (schema.contains("minItems") &&
                value.size() < schema["minItems"].get<std::size_t>()) {
                out->push_back(where + ": fewer items than minItems");
            }
            if (schema.contains("maxItems") &&
                value.size() > schema["maxItems"].get<std::size_t>()) {
                out->push_back(where + ": more items than maxItems");
            }
            if (schema.contains("items")) {
                for (std::size_t i = 0; i < value.size(); ++i) {
                    check(schema["items"], value[i], where + "[" + std::to_string(i) + "]", out);
                }
            }
        }
        if (value.is_object()) {
            if (schema.contains("required")) {
                for (const auto& name : schema["required"]) {
                    if (!value.contains(name.get<std::string>())) {
                        out->push_back(where + ": missing required '" + name.get<std::string>() +
                                       "'");
                    }
                }
            }
            const Json empty  = Json::object();
            const Json& props = schema.contains("properties") ? schema["properties"] : empty;
            for (auto it = value.begin(); it != value.end(); ++it) {
                if (props.contains(it.key())) {
                    check(props[it.key()], it.value(), where + "." + it.key(), out);
                } else if (schema.contains("additionalProperties")) {
                    const Json& extra = schema["additionalProperties"];
                    if (extra.is_boolean() && !extra.get<bool>()) {
                        out->push_back(where + ": '" + it.key() + "' is not described");
                    } else if (extra.is_object()) {
                        check(extra, it.value(), where + "." + it.key(), out);
                    }
                }
            }
        }
    }

    Json doc_;
};

}  // namespace testing_support
}  // namespace webhmi

#endif  // WEBHMI_TESTS_OPENAPI_VALIDATOR_H
