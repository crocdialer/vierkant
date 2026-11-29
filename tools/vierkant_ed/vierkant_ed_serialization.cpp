#include <serialization/optional_nvp_json.hpp>

#include "vierkant_ed_serialization.hpp"

namespace vierkant_ed
{

void save_settings(std::ostream &os, const VierkantEd::settings_t &settings)
{
    cereal::JSONOutputArchive archive(os);
    archive(settings);
}

std::optional<VierkantEd::settings_t> load_settings(std::istream &is)
{
    try
    {
        VierkantEd::settings_t settings = {};
        cereal::JSONInputArchive archive(is);
        archive(settings);
        return settings;
    } catch(const std::exception &) { return {}; }
}

}// namespace vierkant_ed
