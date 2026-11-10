// Minimal JSON reader for release manifests. Hostile input never panics:
// bad syntax, deep nesting or bad escapes give `None`.
//
// `Json` is a data-carrying enum: `struct Json : std::variant<..>` whose
// variant structs live directly in `update::json` (the module namespace
// already has the enum's snake-case name).
#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace update::json {

struct Json;

struct Null {
    bool operator==(const Null&) const = default;
};
struct Bool {
    bool _0 = false;
    bool operator==(const Bool&) const = default;
};
// Number as written, e.g. `"12.5e3"` (manifests need none).
struct Num {
    std::string _0;
    bool operator==(const Num&) const = default;
};
struct Str {
    std::string _0;
    bool operator==(const Str&) const = default;
};
struct Arr {
    std::vector<Json> _0;
    bool operator==(const Arr&) const;
};
struct Obj {
    std::vector<std::pair<std::string, Json>> _0;
    bool operator==(const Obj&) const;
};

struct Json : std::variant<Null, Bool, Num, Str, Arr, Obj> {
    using variant::variant;
    bool operator==(const Json&) const = default;

    // Member of an object, e.g. `j.get("version")`.
    const Json* get(std::string_view key) const;

    std::optional<std::string_view> str() const;

    std::span<const Json> items() const;
};

// Defined here, after `Json` is complete.
inline bool Arr::operator==(const Arr& o) const {
    return _0 == o._0;
}
inline bool Obj::operator==(const Obj& o) const {
    return _0 == o._0;
}

// Whole text as one value; trailing garbage is an error.
std::optional<Json> parse(std::string_view text);

} // namespace update::json
