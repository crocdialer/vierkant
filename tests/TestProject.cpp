#include <gtest/gtest.h>

#include <fstream>
#include <random>

#include <vierkant/project.hpp>

namespace
{

//! a scoped temp-directory, removed on destruction.
struct temp_dir_t
{
    std::filesystem::path path = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path()) /
                                 ("vierkant_project_test_" + std::to_string(std::random_device()()));
    temp_dir_t() { std::filesystem::create_directories(path); }
    ~temp_dir_t() { std::filesystem::remove_all(path); }
};

}// namespace

TEST(Project, key_resolve)
{
    temp_dir_t dir;
    const vierkant::project_paths_t project = {.root = dir.path / "game"};

    // below the root: relative, and back
    const auto model_path = project.root / "models" / "bot.glb";
    EXPECT_EQ(project.key(model_path), "models/bot.glb");
    EXPECT_EQ(project.key(project.root / "scenes" / ".." / "models" / "bot.glb"), "models/bot.glb");
    EXPECT_EQ(project.resolve("models/bot.glb"), model_path);

    // outside the root: absolute, and back. a shared name-prefix does not count as below
    for(const auto &outside: {dir.path / "bot.glb", dir.path / "game_2" / "bot.glb"})
    {
        EXPECT_EQ(project.key(outside), outside.generic_string());
        EXPECT_EQ(project.resolve(project.key(outside)), outside);
    }
    EXPECT_TRUE(project.key({}).empty());
}

TEST(Project, cache_layout)
{
    temp_dir_t dir;
    const vierkant::project_paths_t project = {.root = dir.path};
    const auto cache = dir.path / "cache";
    const vierkant::bake_settings_t bake = {.compress_textures = true};

    EXPECT_EQ(project.model_bundle("a/bot.glb", bake),
              cache / "models" / vierkant::model_bundle_filename("bot.glb", bake.mesh_buffer_params, true));
    EXPECT_EQ(project.texture_bundle("a/wood.png", bake, vierkant::bcn::BC5),
              cache / "textures" / vierkant::texture_bundle_filename("a/wood.png", true, vierkant::bcn::BC5));
    EXPECT_EQ(project.material_bundle("levels/one.json"), cache / "materials" / "one.4km");
    EXPECT_EQ(project.environment_bundle("a/sky.hdr").parent_path(), cache / "environments");
    EXPECT_EQ(project.zip_archive(), dir.path / "cache.zip");

    // each setting is part of a model's cache-filename
    auto no_compression = bake, omm = bake, lods = bake;
    no_compression.compress_textures = false;
    omm.opacity_micromaps = true;
    lods.mesh_buffer_params.generate_lods = true;
    for(const auto &other: {no_compression, omm, lods})
    {
        EXPECT_NE(project.model_bundle("a/bot.glb", bake), project.model_bundle("a/bot.glb", other));
    }
}

TEST(Project, bake_settings_roundtrip)
{
    temp_dir_t dir;
    const vierkant::project_paths_t project = {.root = dir.path};

    // missing file
    EXPECT_FALSE(vierkant::load_bake_settings(project.bake_settings()));

    vierkant::bake_settings_t bake = {.compress_textures = true, .opacity_micromaps = true};
    bake.mesh_buffer_params.generate_lods = true;
    bake.mesh_buffer_params.lod_target_error = 0.03f;
    ASSERT_NE(bake, vierkant::bake_settings_t());
    ASSERT_TRUE(vierkant::save_bake_settings(bake, project.bake_settings()));

    auto loaded = vierkant::load_bake_settings(project.bake_settings());
    ASSERT_TRUE(loaded);
    EXPECT_EQ(*loaded, bake);

    // floats have to survive exactly, they are hashed
    EXPECT_EQ(project.model_bundle("bot.glb", *loaded), project.model_bundle("bot.glb", bake));

    // broken file, not writable
    std::ofstream(project.bake_settings()) << "{ nope";
    EXPECT_FALSE(vierkant::load_bake_settings(project.bake_settings()));
    EXPECT_FALSE(vierkant::save_bake_settings(bake, dir.path / "missing_dir" / "project.json"));
}
