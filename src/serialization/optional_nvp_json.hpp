#pragma once

//! JSON-archive support for OptionalNameValuePair: a missing key falls back to the default.
//! a std::optional is written unwrapped, and an empty one not at all.
//!
//! kept apart from optional_nvp_cereal.hpp because <cereal/archives/json.hpp> drags in rapidjson
//! (~37 headers). include this from translation-units that archive to JSON; the binary
//! asset-bundle path never pays for it.

#include <optional>

#include <cereal/archives/json.hpp>

#include "optional_nvp_cereal.hpp"

namespace cereal
{

template<typename T>
struct is_std_optional : std::false_type
{
};

template<typename T>
struct is_std_optional<std::optional<T>> : std::true_type
{
};

template<typename T>
constexpr bool is_std_optional_v = is_std_optional<std::remove_cvref_t<T>>::value;

template<typename T>
void prologue(JSONInputArchive &, const OptionalNameValuePair<T> &)
{}

template<typename T>
void prologue(JSONOutputArchive &, const OptionalNameValuePair<T> &)
{}

template<typename T>
void epilogue(JSONInputArchive &, const OptionalNameValuePair<T> &)
{}

template<typename T>
void epilogue(JSONOutputArchive &, const OptionalNameValuePair<T> &)
{}

template<class T>
inline void CEREAL_SAVE_FUNCTION_NAME(JSONOutputArchive &ar, OptionalNameValuePair<T> const &t)
{
    if constexpr(is_std_optional_v<T>)
    {
        if(!t.value) { return; }
        ar.setNextName(t.name);
        ar(*t.value);
    }
    else
    {
        ar.setNextName(t.name);
        ar(t.value);
    }
}

template<class T>
inline void CEREAL_LOAD_FUNCTION_NAME(JSONInputArchive &ar, OptionalNameValuePair<T> &t)
{
    ar.setNextName(t.name);

    try
    {
        if constexpr(is_std_optional_v<T>) { ar(t.value.emplace()); }
        else
        {
            ar(t.value);
        }
    } catch(const Exception &e)
    {
        ar.setNextName(nullptr);

        if(std::string(e.what()).find("provided NVP (" + std::string(t.name)) == std::string::npos) { throw; }

        // an absent std::optional is empty, the save above relies on it
        if constexpr(is_std_optional_v<T>) { t.value.reset(); }
        else { t.value = t.defaultValue; }
    }
}

}// namespace cereal
