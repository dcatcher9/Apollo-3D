/**
 * @file tests/unit/test_video_directx_shaders.cpp
 * @brief Compile the DirectX shaders and run the Host 3D shader cache and passes on a D3D11 device.
 */
#include "test_video_support.h"

namespace platf::dxgi {
  int init();
  blob_t compile_shader(LPCSTR file, LPCSTR entrypoint, LPCSTR shader_model);
}

TEST(DirectxShaderTest, CompilesAllColorShaderVariants) {
  // D3DCompileFromFile does not require a D3D device. This covers BGRA8, FP16 SDR, PQ,
  // planar luma, both chroma sitings, and the HDR cursor shader in one focused check.
  EXPECT_EQ(platf::dxgi::init(), 0);
}

TEST(DirectxShaderTest, BgraYuvConvertersCompileWithoutDiagnostics) {
  using Microsoft::WRL::ComPtr;

  // These are the three entry points that include convert_base.hlsl. FXC previously emitted an
  // X4000 "potentially uninitialized CONVERT_FUNCTION" warning for each one at host startup.
  constexpr std::array filenames {
    "convert_yuv420_packed_uv_type0_ps.hlsl",
    "convert_yuv420_packed_uv_type0s_ps.hlsl",
    "convert_yuv420_planar_y_ps.hlsl",
  };
  for (const auto *filename : filenames) {
    const auto path = std::filesystem::path(SUNSHINE_SHADERS_DIR) / filename;
    ComPtr<ID3DBlob> shader;
    ComPtr<ID3DBlob> diagnostics;
    const auto status = D3DCompileFromFile(
      path.c_str(),
      nullptr,
      D3D_COMPILE_STANDARD_FILE_INCLUDE,
      "main_ps",
      "ps_5_0",
      D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
      0,
      &shader,
      &diagnostics
    );
    const std::string_view diagnostic_text = diagnostics ?
                                               std::string_view {
                                                 static_cast<const char *>(
                                                   diagnostics->GetBufferPointer()
                                                 ),
                                                 diagnostics->GetBufferSize()
                                               } :
                                               std::string_view {};
    ASSERT_TRUE(SUCCEEDED(status)) << filename << ": " << diagnostic_text;
    EXPECT_TRUE(diagnostic_text.empty()) << filename << ": " << diagnostic_text;
  }
}

TEST(DirectxShaderTest, ProductionV2ShadersArePermanentPrewarmSet) {
  namespace cache = models::host_sbs_shader_cache;
  const std::filesystem::path shader_root = SUNSHINE_SHADERS_DIR;
  const auto assets_dir = shader_root.parent_path().parent_path();
  ASSERT_TRUE(cache::prewarm(assets_dir));
  const auto statistics_after_prewarm = cache::cache_statistics();
  const auto producer_sources = cache::snapshot_sources(
    shader_root,
    cache::parallax_v2_producer_specs
  );
  ASSERT_TRUE(producer_sources);

  // The preprocess-only fused closure remains available only to compute the calibrated
  // model-input identity. Its sole production entry point is owned exactly once by the full
  // producer closure; this test deliberately never requests bytecode from the smaller snapshot.
  const auto preprocess_sources = cache::snapshot_sources(
    shader_root,
    cache::preprocess_specs
  );
  ASSERT_TRUE(preprocess_sources);
  EXPECT_FALSE(cache::source_closure_sha256(preprocess_sources).empty());
  for (const auto &preprocess : cache::preprocess_specs) {
    const auto producer_matches = std::count_if(
      cache::parallax_v2_producer_specs.begin(),
      cache::parallax_v2_producer_specs.end(),
      [&preprocess](const cache::shader_spec &producer) {
        return producer.filename == preprocess.filename &&
               producer.entrypoint == preprocess.entrypoint &&
               producer.target == preprocess.target;
      }
    );
    EXPECT_EQ(producer_matches, 1) << preprocess.filename;
  }

  for (const auto &producer : cache::parallax_v2_producer_specs) {
    const auto first = cache::get(producer_sources, producer);
    const auto second = cache::get(producer_sources, producer);
    ASSERT_TRUE(first) << producer.filename;
    ASSERT_TRUE(second) << producer.filename;
    EXPECT_EQ(first.get(), second.get()) << producer.filename;
    const auto exact_matches = std::count_if(
      cache::parallax_v2_producer_specs.begin(),
      cache::parallax_v2_producer_specs.end(),
      [&producer](const cache::shader_spec &candidate) {
        return candidate.filename == producer.filename &&
               candidate.entrypoint == producer.entrypoint &&
               candidate.target == producer.target;
      }
    );
    EXPECT_EQ(exact_matches, 1) << producer.filename;
    EXPECT_EQ(producer.filename.find("roi"), std::string_view::npos);
  }

  const auto has_producer_shader = [](const cache::shader_spec &wanted) {
    return std::ranges::any_of(
      cache::parallax_v2_producer_specs,
      [&](const cache::shader_spec &candidate) {
        return candidate.filename == wanted.filename &&
               candidate.entrypoint == wanted.entrypoint &&
               candidate.target == wanted.target;
      }
    );
  };
  // The picture's history, both preprocess programs and the text protection run for every new depth.
  EXPECT_TRUE(has_producer_shader(cache::depth_field_history));
  EXPECT_TRUE(has_producer_shader(cache::host_sbs_text_mask_preprocess));
  EXPECT_TRUE(has_producer_shader(cache::host_sbs_text_identity));
  EXPECT_TRUE(has_producer_shader(cache::host_sbs_text_mask_resolve));
  EXPECT_TRUE(has_producer_shader(cache::host_sbs_near_identical_fused_preprocess));
  EXPECT_TRUE(has_producer_shader(cache::host_sbs_near_identical_tiled_preprocess));

  const auto near_identical_sources = cache::snapshot_sources(
    shader_root,
    cache::near_identical_detector_specs
  );
  ASSERT_TRUE(near_identical_sources);
  for (const auto &detector : cache::near_identical_detector_specs) {
    const auto first = cache::get(near_identical_sources, detector);
    const auto second = cache::get(near_identical_sources, detector);
    ASSERT_TRUE(first) << detector.filename << ':' << detector.entrypoint;
    ASSERT_TRUE(second) << detector.filename << ':' << detector.entrypoint;
    EXPECT_EQ(first.get(), second.get()) << detector.filename << ':' << detector.entrypoint;
  }
  const auto statistics_after_detector_gets = cache::cache_statistics();
  EXPECT_EQ(
    statistics_after_detector_gets.compiled,
    statistics_after_prewarm.compiled
  );
  EXPECT_EQ(
    statistics_after_detector_gets.persistent_writes,
    statistics_after_prewarm.persistent_writes
  );

  const auto live_sources = cache::snapshot_sources(
    shader_root,
    cache::parallax_v2_live_renderer_specs
  );
  ASSERT_TRUE(live_sources);
  for (const auto &live : cache::parallax_v2_live_renderer_specs) {
    const auto first = cache::get(live_sources, live);
    const auto second = cache::get(live_sources, live);
    ASSERT_TRUE(first) << live.filename << ':' << live.entrypoint;
    ASSERT_TRUE(second) << live.filename << ':' << live.entrypoint;
    EXPECT_EQ(first.get(), second.get()) << live.filename << ':' << live.entrypoint;
  }
  const auto flat_sources = cache::snapshot_sources(
    shader_root,
    cache::sbs_flat_fallback_specs
  );
  ASSERT_TRUE(flat_sources);
  for (const auto &flat : cache::sbs_flat_fallback_specs) {
    const auto first = cache::get(flat_sources, flat);
    const auto second = cache::get(flat_sources, flat);
    ASSERT_TRUE(first) << flat.filename << ':' << flat.entrypoint;
    EXPECT_EQ(first.get(), second.get()) << flat.filename << ':' << flat.entrypoint;
  }
  const auto p010_y_sources = cache::snapshot_sources(
    shader_root,
    cache::parallax_v2_p010_y_specs
  );
  ASSERT_TRUE(p010_y_sources);
  EXPECT_EQ(
    cache::source_closure_sha256(p010_y_sources),
    cache::parallax_v2_p010_y_source_closure_sha256
  );
  const auto p010_y_shader = cache::get(
    p010_y_sources,
    cache::parallax_v2_p010_y_renderer
  );
  ASSERT_TRUE(p010_y_shader);
  EXPECT_EQ(cache::parallax_v2_live_renderer_specs.size(), 3u);
  EXPECT_EQ(cache::parallax_v2_p010_y_specs.size(), 1u);
  EXPECT_EQ(cache::near_identical_detector_specs.size(), 2u);
  EXPECT_EQ(cache::sbs_flat_fallback_specs.size(), 2u);
  // Mapping, mask and ten TAP2 entry points stay out of the live prewarm set.
  EXPECT_EQ(cache::parallax_v2_live_diagnostic_specs.size(), 12u);
}

TEST(DirectxShaderTest, LoadsPackagedProductionShadersWithoutRuntimeCompilation) {
  namespace cache = models::host_sbs_shader_cache;
  namespace fs = std::filesystem;
  const auto unique = std::to_string(GetCurrentProcessId()) + "-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  const auto temporary_root =
    fs::temp_directory_path() / ("apollo-packaged-production-shaders-" + unique);
  ASSERT_TRUE(fs::create_directory(temporary_root));

  struct cleanup_t {
    fs::path root;

    ~cleanup_t() {
      const auto *configured_cache = std::getenv("SUNSHINE_TEST_HOST_SBS_SHADER_CACHE");
      cache::configure_persistent_cache(configured_cache ? configured_cache : "");
      std::error_code ignored;
      fs::remove_all(root, ignored);
    }
  } cleanup {temporary_root};

  const auto assets_dir = temporary_root / "assets";
  const auto shader_root = assets_dir / "shaders" / "directx";
  fs::create_directories(shader_root.parent_path());
  // A separate installation root misses the process-local cache even if other tests prewarmed it.
  fs::copy(SUNSHINE_SHADERS_DIR, shader_root, fs::copy_options::recursive);
  cache::configure_persistent_cache(temporary_root / "cache");

  const auto before = cache::cache_statistics();
  ASSERT_TRUE(cache::prewarm(assets_dir));
  const auto prewarmed = cache::cache_statistics();
  std::size_t expected_embedded_hits = 0u;
  for (const auto &set : cache::production_prewarm_sets) {
    expected_embedded_hits += set.specs.size();
  }
  EXPECT_EQ(prewarmed.embedded_hits - before.embedded_hits, expected_embedded_hits);
  EXPECT_EQ(prewarmed.memory_hits, before.memory_hits);
  EXPECT_EQ(prewarmed.persistent_hits, before.persistent_hits);
  EXPECT_EQ(prewarmed.persistent_writes, before.persistent_writes);
  EXPECT_EQ(prewarmed.compiled, before.compiled);

  const auto p010_sources = cache::snapshot_sources(shader_root, cache::parallax_v2_p010_y_specs);
  ASSERT_TRUE(p010_sources);
  ASSERT_EQ(
    cache::source_closure_sha256(p010_sources),
    cache::parallax_v2_p010_y_source_closure_sha256
  );
  ASSERT_TRUE(cache::get(p010_sources, cache::parallax_v2_p010_y_renderer));
  const auto p010_loaded = cache::cache_statistics();
  EXPECT_EQ(p010_loaded.embedded_hits - prewarmed.embedded_hits, 1u);
  EXPECT_EQ(p010_loaded.memory_hits, prewarmed.memory_hits);
  EXPECT_EQ(p010_loaded.persistent_hits, prewarmed.persistent_hits);
  EXPECT_EQ(p010_loaded.persistent_writes, prewarmed.persistent_writes);
  EXPECT_EQ(p010_loaded.compiled, prewarmed.compiled);

  const auto &producer = cache::production_prewarm_sets.front();
  std::ofstream changed(shader_root / producer.specs.front().filename, std::ios::binary | std::ios::app);
  changed << "\n// Deliberate production source closure change.\n";
  changed.close();
  ASSERT_TRUE(changed.good());
  const auto changed_sources = cache::snapshot_sources(shader_root, producer.specs);
  ASSERT_TRUE(changed_sources);
  ASSERT_NE(cache::source_closure_sha256(changed_sources), producer.closure);
  EXPECT_FALSE(cache::prewarm(assets_dir));
  const auto rejected = cache::cache_statistics();
  EXPECT_EQ(rejected.embedded_hits, p010_loaded.embedded_hits);
  EXPECT_EQ(rejected.memory_hits, p010_loaded.memory_hits);
  EXPECT_EQ(rejected.persistent_hits, p010_loaded.persistent_hits);
  EXPECT_EQ(rejected.persistent_writes, p010_loaded.persistent_writes);
  EXPECT_EQ(rejected.compiled, p010_loaded.compiled);
}

TEST(DirectxShaderTest, LoadsPackagedDisplayShadersBitForBitWithoutRuntimeCompilation) {
  using Microsoft::WRL::ComPtr;
  using platf::dxgi::display_shader_specs;
  namespace cache = models::host_sbs_shader_cache;
  namespace fs = std::filesystem;

  const auto unique = std::to_string(GetCurrentProcessId()) + "-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  const auto root = fs::temp_directory_path() / ("apollo-packaged-display-shaders-" + unique);
  ASSERT_TRUE(fs::create_directory(root));
  struct cleanup_t {
    fs::path root;

    ~cleanup_t() {
      const auto *configured_cache = std::getenv("SUNSHINE_TEST_HOST_SBS_SHADER_CACHE");
      cache::configure_persistent_cache(configured_cache ? configured_cache : "");
      std::error_code ignored;
      fs::remove_all(root, ignored);
    }
  } cleanup {root};

  const auto source_root = fs::canonical(SUNSHINE_SHADERS_DIR);
  const auto shipped = cache::snapshot_sources(source_root, display_shader_specs);
  ASSERT_TRUE(shipped);
  const auto shader_root = root / "assets" / "shaders" / "directx";
  for (const auto &source : cache::source_paths(shipped)) {
    const auto destination = shader_root / fs::relative(source, source_root);
    fs::create_directories(destination.parent_path());
    ASSERT_TRUE(fs::copy_file(source, destination));
  }
  const auto sources = cache::snapshot_sources(shader_root, display_shader_specs);
  ASSERT_TRUE(sources);
  ASSERT_EQ(cache::source_closure_sha256(sources), cache::source_closure_sha256(shipped));
  const auto persistent = root / "cache";
  cache::configure_persistent_cache(persistent);

  const auto compile_direct = [](const fs::path &path, const cache::shader_spec &spec, UINT flags) {
    ComPtr<ID3DBlob> shader;
    ComPtr<ID3DBlob> diagnostics;
    const auto status = D3DCompileFromFile(
      path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, spec.entrypoint.data(),
      spec.target.data(), flags, 0, &shader, &diagnostics
    );
    EXPECT_TRUE(SUCCEEDED(status)) << (diagnostics ?
                                        static_cast<const char *>(diagnostics->GetBufferPointer()) : "");
    return shader;
  };
  const auto before = cache::cache_statistics();
  constexpr auto optimized_flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
  static_assert(display_shader_specs.size() == 38u);
  for (const auto &spec : display_shader_specs) {
    SCOPED_TRACE(std::string {spec.filename});
    const auto embedded = cache::get_embedded(sources, spec);
    ASSERT_TRUE(embedded);
    const auto direct = compile_direct(shader_root / spec.filename, spec, optimized_flags);
    ASSERT_TRUE(direct);
    ASSERT_EQ(embedded->size(), direct->GetBufferSize());
    EXPECT_EQ(std::memcmp(embedded->data(), direct->GetBufferPointer(), embedded->size()), 0);
  }

  const auto cursor = std::find_if(display_shader_specs.begin(), display_shader_specs.end(), [](const auto &spec) {
    return spec.filename == "cursor_ps.hlsl";
  });
  ASSERT_NE(cursor, display_shader_specs.end());
  const auto cursor_path = shader_root / cursor->filename;
  constexpr std::string_view original_sample = "return cursor.Sample(def_sampler, input.tex_coord, 0);";
  auto cursor_source = [&] {
    std::ifstream input(cursor_path, std::ios::binary);
    return std::string {std::istreambuf_iterator<char> {input}, std::istreambuf_iterator<char> {}};
  }();
  const auto sample = cursor_source.find(original_sample);
  ASSERT_NE(sample, std::string::npos);
  cursor_source.replace(sample, original_sample.size(), "return 0.5f * cursor.Sample(def_sampler, input.tex_coord, 0);");
  std::ofstream edit(cursor_path, std::ios::binary | std::ios::trunc);
  edit << cursor_source;
  edit.close();
  ASSERT_TRUE(edit.good());
  const auto changed = cache::snapshot_sources(shader_root, display_shader_specs);
  ASSERT_TRUE(changed);
  ASSERT_NE(cache::source_closure_sha256(changed), cache::source_closure_sha256(sources));
  EXPECT_FALSE(cache::get_embedded(changed, *cursor));
  EXPECT_FALSE(cache::get_embedded(changed, display_shader_specs.front()));

  const auto after = cache::cache_statistics();
  EXPECT_EQ(after.embedded_hits - before.embedded_hits, display_shader_specs.size());
  EXPECT_EQ(after.memory_hits, before.memory_hits);
  EXPECT_EQ(after.persistent_hits, before.persistent_hits);
  EXPECT_EQ(after.persistent_writes, before.persistent_writes);
  EXPECT_EQ(after.rejected_artifacts, before.rejected_artifacts);
  EXPECT_EQ(after.compiled, before.compiled);
  EXPECT_FALSE(fs::exists(persistent));

  const auto cursor_path_utf8 = cursor_path.u8string();
  auto fallback = platf::dxgi::compile_shader(
    reinterpret_cast<const char *>(cursor_path_utf8.c_str()), cursor->entrypoint.data(), cursor->target.data()
  );
  ASSERT_TRUE(fallback);
#ifdef NDEBUG
  constexpr auto fallback_flags = optimized_flags;
#else
  constexpr auto fallback_flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
  const auto direct = compile_direct(cursor_path, *cursor, fallback_flags);
  ASSERT_TRUE(direct);
  ASSERT_EQ(fallback->GetBufferSize(), direct->GetBufferSize());
  EXPECT_EQ(std::memcmp(fallback->GetBufferPointer(), direct->GetBufferPointer(), direct->GetBufferSize()), 0);
}

TEST(DirectxShaderTest, PersistentHostSbsCacheSurvivesProcessEquivalentRoots) {
  namespace cache = models::host_sbs_shader_cache;
  const auto unique = std::to_string(
    std::chrono::steady_clock::now().time_since_epoch().count()
  );
  const auto temporary_root =
    std::filesystem::temp_directory_path() /
    ("apollo-host-sbs-shader-cache-test-" + unique);
  // Reproduce a long profile directory regardless of the test runner's TEMP.
  // A 64-digit key and .dxbc still fit, but appending a writer suffix does not.
  auto cache_directory = temporary_root / "cache";
  constexpr std::size_t directory_length = 254u - 1u - 64u - 5u;
  if (cache_directory.native().size() < directory_length) {
    cache_directory += std::string(directory_length - cache_directory.native().size(), 'x');
  }

  struct cleanup_t {
    std::filesystem::path root;

    ~cleanup_t() {
      cache::configure_persistent_cache({});
      std::error_code ignored;
      std::filesystem::remove_all(root, ignored);
    }
  } cleanup {temporary_root};

  constexpr cache::shader_spec spec {
    "persistent_cache_test_cs.hlsl",
    "main",
    "cs_5_0"
  };
  constexpr std::array specs {spec};
  constexpr std::string_view source =
    "RWStructuredBuffer<uint> Output : register(u0);\n"
    "[numthreads(1, 1, 1)]\n"
    "void main(uint3 id : SV_DispatchThreadID) { Output[id.x] = 7u; }\n";
  const auto make_snapshot = [&](const std::string &name) {
    const auto root = temporary_root / name;
    std::error_code error;
    std::filesystem::create_directories(root, error);
    EXPECT_FALSE(error);
    std::ofstream output(root / spec.filename, std::ios::binary | std::ios::trunc);
    output.write(source.data(), static_cast<std::streamsize>(source.size()));
    output.close();
    EXPECT_TRUE(output.good());
    return cache::snapshot_sources(root, specs);
  };

  cache::configure_persistent_cache(cache_directory);
  const auto initial = cache::cache_statistics();
  const auto first_sources = make_snapshot("root-a");
  ASSERT_TRUE(first_sources);
  const auto first = cache::get(first_sources, spec);
  ASSERT_TRUE(first);
  const auto after_first = cache::cache_statistics();
  EXPECT_EQ(after_first.compiled - initial.compiled, 1u);
  EXPECT_EQ(after_first.persistent_writes - initial.persistent_writes, 1u);

  // A different install root with the same authenticated closure models a fresh process: the
  // process-local key misses because it includes the root, while the persistent key intentionally
  // does not. No FXC invocation is needed.
  const auto second_sources = make_snapshot("root-b");
  ASSERT_TRUE(second_sources);
  const auto second = cache::get(second_sources, spec);
  ASSERT_TRUE(second);
  EXPECT_EQ(*first, *second);
  const auto after_second = cache::cache_statistics();
  EXPECT_EQ(after_second.persistent_hits - after_first.persistent_hits, 1u);
  EXPECT_EQ(after_second.compiled, after_first.compiled);

  std::vector<std::filesystem::path> artifacts;
  for (const auto &entry : std::filesystem::directory_iterator(cache_directory)) {
    if (entry.is_regular_file() && entry.path().extension() == ".dxbc") {
      artifacts.push_back(entry.path());
    }
  }
  ASSERT_EQ(artifacts.size(), 1u);
  {
    std::ofstream corrupt(artifacts.front(), std::ios::binary | std::ios::trunc);
    corrupt << "corrupt";
  }
  const auto third_sources = make_snapshot("root-c");
  ASSERT_TRUE(third_sources);
  const auto third = cache::get(third_sources, spec);
  ASSERT_TRUE(third);
  EXPECT_EQ(*first, *third);
  const auto after_third = cache::cache_statistics();
  EXPECT_EQ(
    after_third.rejected_artifacts - after_second.rejected_artifacts,
    1u
  );
  EXPECT_EQ(after_third.compiled - after_second.compiled, 1u);
  EXPECT_EQ(
    after_third.persistent_writes - after_second.persistent_writes,
    1u
  );

  const auto fourth_sources = make_snapshot("root-d");
  ASSERT_TRUE(fourth_sources);
  const auto fourth = cache::get(fourth_sources, spec);
  ASSERT_TRUE(fourth);
  EXPECT_EQ(*first, *fourth);
  const auto after_fourth = cache::cache_statistics();
  EXPECT_EQ(after_fourth.persistent_hits - after_third.persistent_hits, 1u);
  EXPECT_EQ(after_fourth.compiled, after_third.compiled);
}

TEST(DirectxShaderTest, FixedShapeHostSbsCacheOwnsAuthenticatedSourceSnapshots) {
  namespace cache = models::host_sbs_shader_cache;
  const auto unique = std::to_string(
    std::chrono::steady_clock::now().time_since_epoch().count()
  );
  const auto shader_root =
    std::filesystem::temp_directory_path() / ("apollo-sbs-shader-cache-" + unique);
  ASSERT_TRUE(std::filesystem::create_directories(shader_root));

  struct cleanup_t {
    std::filesystem::path path;

    ~cleanup_t() {
      std::error_code error;
      std::filesystem::remove_all(path, error);
    }
  } cleanup {shader_root};

  const auto root_path = shader_root / "root.hlsl";
  const auto include_path = shader_root / "shared.hlsl";
  const std::string root_source =
    "#include \"shared.hlsl\"\n"
    "RWStructuredBuffer<float> Out : register(u0);\n"
    "[numthreads(1, 1, 1)]\n"
    "void main(uint3 id : SV_DispatchThreadID) { Out[0] = SHARED_VALUE; }\n";
  const auto write_source = [](const std::filesystem::path &path, const std::string_view source) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(source.data(), static_cast<std::streamsize>(source.size()));
    return output.good();
  };
  ASSERT_TRUE(write_source(root_path, root_source));
  ASSERT_TRUE(write_source(include_path, "#define SHARED_VALUE 1.0f\n"));

  constexpr std::array specs {cache::shader_spec {"root.hlsl"}};
  const auto initial = cache::snapshot_sources(shader_root, specs);
  ASSERT_TRUE(initial);
  const auto initial_digest = cache::source_closure_sha256(initial);
  ASSERT_EQ(initial_digest.size(), 64u);

  // The snapshot owns A's bytes. A disk mutation before compilation cannot create bytecode B
  // carrying identity A; a new snapshot receives a new transitive-closure identity.
  ASSERT_TRUE(write_source(include_path, "#define SHARED_VALUE 2.0f\n"));
  const auto initial_bytecode = cache::get(initial, specs.front());
  ASSERT_TRUE(initial_bytecode);
  const auto changed = cache::snapshot_sources(shader_root, specs);
  ASSERT_TRUE(changed);
  EXPECT_NE(cache::source_closure_sha256(changed), initial_digest);
  const auto changed_bytecode = cache::get(changed, specs.front());
  ASSERT_TRUE(changed_bytecode);
  EXPECT_NE(*initial_bytecode, *changed_bytecode);

  ASSERT_TRUE(write_source(include_path, "#define SHARED_VALUE 1.0f\n"));
  const auto restored = cache::snapshot_sources(shader_root, specs);
  ASSERT_TRUE(restored);
  EXPECT_EQ(cache::source_closure_sha256(restored), initial_digest);
  EXPECT_EQ(cache::get(restored, specs.front()), initial_bytecode);

  // Root/spec changes are bound; an unrelated file is not. Line-ending conversion is normalized
  // so a Git CRLF checkout does not invalidate the reviewed source contract.
  ASSERT_TRUE(write_source(shader_root / "unrelated.hlsl", "// unrelated\n"));
  EXPECT_EQ(
    cache::source_closure_sha256(cache::snapshot_sources(shader_root, specs)),
    initial_digest
  );
  ASSERT_TRUE(write_source(root_path, root_source + "// changed generation\n"));
  const auto current = cache::snapshot_sources(shader_root, specs);
  ASSERT_TRUE(current);
  EXPECT_NE(cache::source_closure_sha256(current), initial_digest);
  constexpr std::array different_entry {
    cache::shader_spec {"root.hlsl", "different", "cs_5_0"}
  };
  EXPECT_NE(
    cache::source_closure_sha256(cache::snapshot_sources(shader_root, different_entry)),
    cache::source_closure_sha256(current)
  );
  constexpr std::array different_target {
    cache::shader_spec {"root.hlsl", "main", "cs_4_0"}
  };
  EXPECT_NE(
    cache::source_closure_sha256(cache::snapshot_sources(shader_root, different_target)),
    cache::source_closure_sha256(current)
  );
  ASSERT_TRUE(write_source(root_path,
                           "#include \"shared.hlsl\"\r\n"
                           "RWStructuredBuffer<float> Out : register(u0);\r\n"
                           "[numthreads(1, 1, 1)]\r\n"
                           "void main(uint3 id : SV_DispatchThreadID) { Out[0] = SHARED_VALUE; }\r\n"));
  ASSERT_TRUE(write_source(include_path, "#define SHARED_VALUE 1.0f\r\n"));
  EXPECT_EQ(
    cache::source_closure_sha256(cache::snapshot_sources(shader_root, specs)),
    initial_digest
  );
  ASSERT_TRUE(write_source(root_path,
                           "#include \"shared.hlsl\"\r"
                           "RWStructuredBuffer<float> Out : register(u0);\r"
                           "[numthreads(1, 1, 1)]\r"
                           "void main(uint3 id : SV_DispatchThreadID) { Out[0] = SHARED_VALUE; }\r"));
  ASSERT_TRUE(write_source(include_path, "#define SHARED_VALUE 1.0f\r"));
  EXPECT_EQ(
    cache::source_closure_sha256(cache::snapshot_sources(shader_root, specs)),
    initial_digest
  );
}

TEST(DirectxShaderTest, FixedShapeHostSbsCacheCompilesAuthenticatedNestedIncludeEdges) {
  namespace cache = models::host_sbs_shader_cache;
  const auto unique = std::to_string(
    std::chrono::steady_clock::now().time_since_epoch().count()
  );
  const auto root = std::filesystem::temp_directory_path() /
                    ("apollo-sbs-shader-nested-" + unique);
  ASSERT_TRUE(std::filesystem::create_directories(root / "nested"));

  struct cleanup_t {
    std::filesystem::path path;

    ~cleanup_t() {
      std::error_code error;
      std::filesystem::remove_all(path, error);
    }
  } cleanup {root};

  const auto write_source = [](const std::filesystem::path &path, const std::string_view source) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(source.data(), static_cast<std::streamsize>(source.size()));
    return output.good();
  };
  ASSERT_TRUE(write_source(root / "root.hlsl",
                           "#include \"nested/parent.hlsl\"\n"
                           "RWStructuredBuffer<float> Out : register(u0);\n"
                           "[numthreads(1, 1, 1)]\n"
                           "void main(uint3 id : SV_DispatchThreadID) { Out[0] = NESTED_VALUE; }\n"));
  ASSERT_TRUE(write_source(root / "nested" / "parent.hlsl", "#include \"shared.hlsl\"\n"));
  ASSERT_TRUE(write_source(root / "nested" / "shared.hlsl", "#define NESTED_VALUE 2.0f\n"));
  ASSERT_TRUE(write_source(root / "shared.hlsl", "#define NESTED_VALUE 1.0f\n"));
  constexpr std::array specs {cache::shader_spec {"root.hlsl"}};
  const auto initial = cache::snapshot_sources(root, specs);
  ASSERT_TRUE(initial);
  const auto initial_digest = cache::source_closure_sha256(initial);
  ASSERT_TRUE(cache::get(initial, specs.front()));

  // The same token names a different root file, but that unreachable file is neither hashed nor
  // compiled. The authenticated parent/token edge selects nested/shared.hlsl exactly.
  ASSERT_TRUE(write_source(root / "shared.hlsl", "#define NESTED_VALUE 9.0f\n"));
  const auto unrelated = cache::snapshot_sources(root, specs);
  ASSERT_TRUE(unrelated);
  EXPECT_EQ(cache::source_closure_sha256(unrelated), initial_digest);
  ASSERT_TRUE(write_source(root / "nested" / "shared.hlsl", "#define NESTED_VALUE 3.0f\n"));
  const auto changed = cache::snapshot_sources(root, specs);
  ASSERT_TRUE(changed);
  EXPECT_NE(cache::source_closure_sha256(changed), initial_digest);
  ASSERT_TRUE(cache::get(changed, specs.front()));
}

TEST(DirectxShaderTest, FixedShapeHostSbsCacheRejectsUnauthenticatedIncludes) {
  namespace cache = models::host_sbs_shader_cache;
  const auto unique = std::to_string(
    std::chrono::steady_clock::now().time_since_epoch().count()
  );
  const auto parent = std::filesystem::temp_directory_path() /
                      ("apollo-sbs-shader-include-" + unique);
  const auto root = parent / "root";
  ASSERT_TRUE(std::filesystem::create_directories(root));

  struct cleanup_t {
    std::filesystem::path path;

    ~cleanup_t() {
      std::error_code error;
      std::filesystem::remove_all(path, error);
    }
  } cleanup {parent};

  const auto write_source = [](const std::filesystem::path &path, const std::string_view source) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(source.data(), static_cast<std::streamsize>(source.size()));
    return output.good();
  };
  constexpr std::array specs {cache::shader_spec {"root.hlsl"}};

  ASSERT_TRUE(write_source(root / "root.hlsl", "#include \"missing.hlsl\"\n"));
  EXPECT_FALSE(cache::snapshot_sources(root, specs));
  ASSERT_TRUE(write_source(parent / "outside.hlsl", "#define VALUE 1\n"));
  ASSERT_TRUE(write_source(root / "root.hlsl", "#include \"../outside.hlsl\"\n"));
  EXPECT_FALSE(cache::snapshot_sources(root, specs));
  ASSERT_TRUE(write_source(root / "root.hlsl", "#include <outside.hlsl>\n"));
  EXPECT_FALSE(cache::snapshot_sources(root, specs));
  ASSERT_TRUE(write_source(root / "root.hlsl", "#define WHICH \"outside.hlsl\"\n#include WHICH\n"));
  EXPECT_FALSE(cache::snapshot_sources(root, specs));

  std::error_code symlink_error;
  std::filesystem::create_symlink(parent / "outside.hlsl", root / "linked.hlsl", symlink_error);
  if (!symlink_error) {
    ASSERT_TRUE(write_source(root / "root.hlsl", "#include \"linked.hlsl\"\n"));
    EXPECT_FALSE(cache::snapshot_sources(root, specs));
  }
}

TEST(DirectxShaderTest, CompilesGeneratedAdaptiveStateConsumers) {
  using Microsoft::WRL::ComPtr;

  constexpr std::array shaders {
    std::tuple {"rgb_to_nchw_near_identical_cs.hlsl", "fused_domain_main", "cs_5_0"},
    std::tuple {"rgb_to_nchw_near_identical_cs.hlsl", "fused_tiled_domain_main", "cs_5_0"},
    std::tuple {"depth_field_history_cs.hlsl", "main", "cs_5_0"},
    std::tuple {"host_sbs_text_identity_cs.hlsl", "begin_main", "cs_5_0"},
    std::tuple {"sbs_flat_identity_ps.hlsl", "main_ps", "ps_5_0"},
    std::tuple {"sbs_packed_resample_ps.hlsl", "main_ps", "ps_5_0"},
    std::tuple {"sbs_reprojection_v2_live_ps.hlsl", "main_ps", "ps_5_0"},
    std::tuple {"sbs_reprojection_v2_diagnostics_ps.hlsl", "mapping_ps", "ps_5_0"},
    std::tuple {"sbs_reprojection_v2_diagnostics_ps.hlsl", "mask_ps", "ps_5_0"},
  };
  for (const auto &[filename, entrypoint, target] : shaders) {
    const std::filesystem::path shader_path =
      std::filesystem::path(SUNSHINE_SHADERS_DIR) / filename;
    ComPtr<ID3DBlob> shader_blob;
    ComPtr<ID3DBlob> shader_errors;
    const auto status = D3DCompileFromFile(
      shader_path.c_str(),
      nullptr,
      D3D_COMPILE_STANDARD_FILE_INCLUDE,
      entrypoint,
      target,
      D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
      0,
      &shader_blob,
      &shader_errors
    );
    EXPECT_TRUE(SUCCEEDED(status))
      << filename << ": "
      << (shader_errors ?
            static_cast<const char *>(shader_errors->GetBufferPointer()) :
            "no compiler diagnostics");
  }
}

TEST(DirectxShaderTest, RgbToNchwAreaSamplingMatchesExactFootprints) {
  using Microsoft::WRL::ComPtr;

  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  D3D_FEATURE_LEVEL feature_level {};
  constexpr D3D_FEATURE_LEVEL requested_levels[] = {
    D3D_FEATURE_LEVEL_11_0
  };
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(
    nullptr,
    D3D_DRIVER_TYPE_WARP,
    nullptr,
    0,
    requested_levels,
    static_cast<UINT>(std::size(requested_levels)),
    D3D11_SDK_VERSION,
    &device,
    &feature_level,
    &context
  )));
  ASSERT_GE(feature_level, D3D_FEATURE_LEVEL_11_0);

  const std::filesystem::path shader_path =
    SUNSHINE_SHADERS_DIR "/rgb_to_nchw_cs.hlsl";
  const auto compile_shader = [&](const char *entrypoint) {
    ComPtr<ID3DBlob> bytecode;
    ComPtr<ID3DBlob> diagnostics;
    const auto status = D3DCompileFromFile(
      shader_path.c_str(),
      nullptr,
      D3D_COMPILE_STANDARD_FILE_INCLUDE,
      entrypoint,
      "cs_5_0",
      D3DCOMPILE_OPTIMIZATION_LEVEL3,
      0,
      &bytecode,
      &diagnostics
    );
    EXPECT_TRUE(SUCCEEDED(status))
      << entrypoint << ": "
      << (diagnostics ?
            static_cast<const char *>(diagnostics->GetBufferPointer()) :
            "no compiler diagnostics");
    return bytecode;
  };
  const auto main_bytecode = compile_shader("main");
  ASSERT_TRUE(main_bytecode);

  ComPtr<ID3D11ComputeShader> shader;
  ASSERT_TRUE(SUCCEEDED(device->CreateComputeShader(
    main_bytecode->GetBufferPointer(),
    main_bytecode->GetBufferSize(),
    nullptr,
    &shader
  )));

  using rgba_pixel_t = std::array<float, 4>;
  const auto run_case = [&](
                          UINT source_width,
                          UINT source_height,
                          UINT target_width,
                          UINT target_height,
                          const std::vector<rgba_pixel_t> &source_pixels,
                          std::vector<float> &model_output,
                          std::uint32_t color_mode = 0u,
                          models::depth_tensor_content_rect_t tensor_content = {},
                          std::vector<std::uint32_t> *tensor_exclusion = nullptr,
                          models::depth_source_rect_t source_region = {}
                        ) {
    if (source_pixels.size() != static_cast<std::size_t>(source_width) * source_height) {
      return false;
    }

    D3D11_TEXTURE2D_DESC texture_desc {};
    texture_desc.Width = source_width;
    texture_desc.Height = source_height;
    texture_desc.MipLevels = 1;
    texture_desc.ArraySize = 1;
    texture_desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    texture_desc.SampleDesc.Count = 1;
    texture_desc.Usage = D3D11_USAGE_IMMUTABLE;
    texture_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA texture_data {};
    texture_data.pSysMem = source_pixels.data();
    texture_data.SysMemPitch = source_width * sizeof(rgba_pixel_t);

    ComPtr<ID3D11Texture2D> input_texture;
    ComPtr<ID3D11ShaderResourceView> input_srv;
    if (FAILED(device->CreateTexture2D(&texture_desc, &texture_data, &input_texture)) || FAILED(device->CreateShaderResourceView(input_texture.Get(), nullptr, &input_srv))) {
      return false;
    }

    const auto create_output = [&](
                                 UINT float_count,
                                 ComPtr<ID3D11Buffer> &buffer,
                                 ComPtr<ID3D11UnorderedAccessView> &uav
                               ) {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = float_count * sizeof(float);
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      desc.StructureByteStride = sizeof(float);
      return SUCCEEDED(device->CreateBuffer(&desc, nullptr, &buffer)) &&
             SUCCEEDED(device->CreateUnorderedAccessView(
               buffer.Get(),
               nullptr,
               &uav
             ));
    };

    const UINT target_texels = target_width * target_height;
    ComPtr<ID3D11Buffer> model_buffer;
    ComPtr<ID3D11UnorderedAccessView> model_uav;
    if (!create_output(target_texels * 3u, model_buffer, model_uav)) {
      return false;
    }

    D3D11_TEXTURE2D_DESC exclusion_desc {};
    exclusion_desc.Width = target_width;
    exclusion_desc.Height = target_height;
    exclusion_desc.MipLevels = 1u;
    exclusion_desc.ArraySize = 1u;
    exclusion_desc.Format = DXGI_FORMAT_R32_UINT;
    exclusion_desc.SampleDesc.Count = 1u;
    exclusion_desc.Usage = D3D11_USAGE_DEFAULT;
    exclusion_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    ComPtr<ID3D11Texture2D> exclusion_texture;
    ComPtr<ID3D11UnorderedAccessView> exclusion_uav;
    if (FAILED(device->CreateTexture2D(
          &exclusion_desc, nullptr, &exclusion_texture)) ||
        FAILED(device->CreateUnorderedAccessView(
          exclusion_texture.Get(), nullptr, &exclusion_uav))) {
      return false;
    }

    const models::depth_tensor_shape_t target_shape {
      static_cast<int>(target_width),
      static_cast<int>(target_height),
    };
    if (!tensor_content.valid(target_shape)) {
      tensor_content = {0u, 0u, target_width, target_height};
    }
    if (!source_region.valid()) {
      source_region = {0u, 0u, source_width, source_height};
    }
    if (source_region.right > source_width || source_region.bottom > source_height) {
      return false;
    }
    std::array<std::uint32_t, 16> constants {};
    constants[0] = target_width;
    constants[1] = target_height;
    constants[2] = color_mode;
    constants[9] = tensor_content.left;
    constants[10] = tensor_content.top;
    constants[11] = tensor_content.right;
    constants[12] = tensor_content.bottom;
    D3D11_BUFFER_DESC constant_desc {};
    constant_desc.ByteWidth = sizeof(constants);
    constant_desc.Usage = D3D11_USAGE_IMMUTABLE;
    constant_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA constant_data {};
    constant_data.pSysMem = constants.data();
    ComPtr<ID3D11Buffer> constant_buffer;
    if (FAILED(device->CreateBuffer(&constant_desc, &constant_data, &constant_buffer))) {
      return false;
    }
    const std::array<std::uint32_t, 4> source_region_constants {
      source_region.left,
      source_region.top,
      source_region.right,
      source_region.bottom,
    };
    D3D11_BUFFER_DESC source_region_desc {};
    source_region_desc.ByteWidth = sizeof(source_region_constants);
    source_region_desc.Usage = D3D11_USAGE_IMMUTABLE;
    source_region_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA source_region_data {};
    source_region_data.pSysMem = source_region_constants.data();
    ComPtr<ID3D11Buffer> source_region_buffer;
    if (FAILED(device->CreateBuffer(
          &source_region_desc, &source_region_data, &source_region_buffer
        ))) {
      return false;
    }

    ID3D11ShaderResourceView *input_srvs[] = {input_srv.Get()};
    ID3D11UnorderedAccessView *output_uavs[] = {
      model_uav.Get(),
      exclusion_uav.Get(),
    };
    ID3D11Buffer *constant_buffers[] = {constant_buffer.Get()};
    context->CSSetShader(shader.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 1, input_srvs);
    context->CSSetUnorderedAccessViews(0, 2, output_uavs, nullptr);
    context->CSSetConstantBuffers(0, 1, constant_buffers);
    context->CSSetConstantBuffers(2, 1, source_region_buffer.GetAddressOf());
    context->Dispatch(
      (target_width + 15u) / 16u,
      (target_height + 15u) / 16u,
      1u
    );

    ID3D11ShaderResourceView *null_srvs[] = {nullptr};
    ID3D11UnorderedAccessView *null_uavs[] = {nullptr, nullptr};
    context->CSSetShaderResources(0, 1, null_srvs);
    context->CSSetUnorderedAccessViews(0, 2, null_uavs, nullptr);

    const auto read_buffer = [&](
                               ID3D11Buffer *source,
                               UINT float_count,
                               std::vector<float> &values
                             ) {
      D3D11_BUFFER_DESC staging_desc {};
      source->GetDesc(&staging_desc);
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = 0;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      staging_desc.MiscFlags = 0;
      staging_desc.StructureByteStride = 0;

      ComPtr<ID3D11Buffer> staging;
      if (FAILED(device->CreateBuffer(&staging_desc, nullptr, &staging))) {
        return false;
      }
      context->CopyResource(staging.Get(), source);
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        return false;
      }
      const auto *begin = static_cast<const float *>(mapped.pData);
      values.assign(begin, begin + float_count);
      context->Unmap(staging.Get(), 0);
      return true;
    };

    const auto read_exclusion = [&]() {
      if (!tensor_exclusion) {
        return true;
      }
      auto staging_desc = exclusion_desc;
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = 0u;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> staging;
      if (FAILED(device->CreateTexture2D(&staging_desc, nullptr, &staging))) {
        return false;
      }
      context->CopyResource(staging.Get(), exclusion_texture.Get());
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) {
        return false;
      }
      tensor_exclusion->resize(target_texels);
      for (UINT y = 0u; y < target_height; ++y) {
        std::memcpy(
          tensor_exclusion->data() + static_cast<std::size_t>(y) * target_width,
          static_cast<const std::byte *>(mapped.pData) +
            static_cast<std::size_t>(y) * mapped.RowPitch,
          static_cast<std::size_t>(target_width) * sizeof(std::uint32_t)
        );
      }
      context->Unmap(staging.Get(), 0u);
      return true;
    };

    return read_buffer(
             model_buffer.Get(),
             target_texels * 3u,
             model_output
           ) && read_exclusion();
  };

  constexpr std::array imagenet_mean {0.485f, 0.456f, 0.406f};
  constexpr std::array imagenet_stddev {0.229f, 0.224f, 0.225f};
  const auto reconstructed_channel = [&](
                                       const std::vector<float> &model_output,
                                       UINT target_texels,
                                       UINT target_index,
                                       UINT channel
                                     ) {
    return model_output[channel * target_texels + target_index] *
             imagenet_stddev[channel] +
           imagenet_mean[channel];
  };
  const auto linear_to_srgb = [](float value) {
    value = std::clamp(value, 0.0f, 1.0f);
    return value <= 0.0031308f ?
             value * 12.92f :
             1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
  };
  const auto srgb_to_linear = [](float value) {
    value = std::clamp(value, 0.0f, 1.0f);
    return value <= 0.04045f ?
             value / 12.92f :
             std::pow((value + 0.055f) / 1.055f, 2.4f);
  };
  const auto depth_color_reference = [&](rgba_pixel_t pixel, std::uint32_t color_mode) {
    std::array<float, 3> rgb {pixel[0], pixel[1], pixel[2]};
    if (color_mode == 2u) {
      for (auto &channel : rgb) {
        channel = std::max(channel, 0.0f);
      }
      const float luminance = std::max(
        0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2],
        0.0f
      );
      for (auto &channel : rgb) {
        channel /= 1.0f + luminance;
      }
      const float peak = std::max({rgb[0], rgb[1], rgb[2], 1.0f});
      for (auto &channel : rgb) {
        channel /= peak;
      }
    }
    if (color_mode != 0u) {
      for (auto &channel : rgb) {
        channel = linear_to_srgb(channel);
      }
    } else {
      for (auto &channel : rgb) {
        channel = std::clamp(channel, 0.0f, 1.0f);
      }
    }
    return rgb;
  };

  {
    std::vector<rgba_pixel_t> source_pixels(
      25,
      rgba_pixel_t {0.0f, 0.0f, 0.0f, 1.0f}
    );
    source_pixels[12] = {1.0f, 1.0f, 1.0f, 1.0f};
    std::vector<float> model_output;
    ASSERT_TRUE(run_case(
      5,
      5,
      1,
      1,
      source_pixels,
      model_output
    ));
    ASSERT_EQ(model_output.size(), 3u);
    for (UINT channel = 0; channel < 3u; ++channel) {
      EXPECT_NEAR(
        reconstructed_channel(model_output, 1, 0, channel),
        1.0f / 25.0f,
        2e-6f
      );
    }
  }

  {
    std::vector<rgba_pixel_t> source_pixels {
      rgba_pixel_t {0.0f, 0.0f, 0.0f, 1.0f},
      rgba_pixel_t {0.3f, 0.3f, 0.3f, 1.0f},
      rgba_pixel_t {0.6f, 0.6f, 0.6f, 1.0f}
    };
    std::vector<float> model_output;
    ASSERT_TRUE(run_case(
      3,
      1,
      2,
      1,
      source_pixels,
      model_output
    ));
    ASSERT_EQ(model_output.size(), 6u);
    constexpr std::array expected_model_values {0.1f, 0.5f};
    for (UINT target_index = 0; target_index < 2u; ++target_index) {
      for (UINT channel = 0; channel < 3u; ++channel) {
        EXPECT_NEAR(
          reconstructed_channel(model_output, 2, target_index, channel),
          expected_model_values[target_index],
          2e-6f
        );
      }
    }
  }

  // FP16 Advanced-Color SDR is linear, not already encoded sRGB. Execute the real shader path
  // and verify each source sample enters the common display-referred model domain exactly once.
  {
    const rgba_pixel_t source {0.18f, 0.0031308f, 2.0f, 1.0f};
    std::vector<float> model_output;
    ASSERT_TRUE(run_case(
      1,
      1,
      1,
      1,
      {source},
      model_output,
      static_cast<std::uint32_t>(models::input_color_space::linear_sdr)
    ));
    const auto expected = depth_color_reference(source, 1u);
    for (UINT channel = 0; channel < 3u; ++channel) {
      const float actual = reconstructed_channel(model_output, 1u, 0u, channel);
      EXPECT_TRUE(std::isfinite(actual));
      EXPECT_NEAR(actual, expected[channel], 3e-6f);
    }
  }

  // Transfer-equivalent SDR capture must produce the same model tensor. This protects the
  // per-source conversion-before-area-resize order.
  {
    const std::vector<rgba_pixel_t> encoded {
      {0.10f, 0.25f, 0.50f, 1.0f},
      {0.20f, 0.30f, 0.60f, 1.0f},
      {0.30f, 0.40f, 0.70f, 1.0f},
      {0.40f, 0.50f, 0.80f, 1.0f},
      {0.15f, 0.35f, 0.55f, 1.0f},
      {0.25f, 0.45f, 0.65f, 1.0f},
      {0.35f, 0.55f, 0.75f, 1.0f},
      {0.45f, 0.65f, 0.85f, 1.0f},
      {0.12f, 0.22f, 0.42f, 1.0f},
      {0.22f, 0.32f, 0.52f, 1.0f},
      {0.32f, 0.42f, 0.62f, 1.0f},
      {0.42f, 0.52f, 0.72f, 1.0f},
      {0.18f, 0.28f, 0.48f, 1.0f},
      {0.28f, 0.38f, 0.58f, 1.0f},
      {0.38f, 0.48f, 0.68f, 1.0f},
      {0.48f, 0.58f, 0.78f, 1.0f},
    };
    auto linear = encoded;
    for (auto &pixel : linear) {
      for (UINT channel = 0; channel < 3u; ++channel) {
        pixel[channel] = srgb_to_linear(pixel[channel]);
      }
    }
    std::vector<float> encoded_model;
    std::vector<float> linear_model;
    ASSERT_TRUE(run_case(4, 4, 2, 2, encoded, encoded_model, 0u));
    ASSERT_TRUE(run_case(4, 4, 2, 2, linear, linear_model, 1u));
    ASSERT_EQ(encoded_model.size(), linear_model.size());
    for (std::size_t index = 0; index < encoded_model.size(); ++index) {
      EXPECT_NEAR(encoded_model[index], linear_model[index], 6e-6f);
    }
  }

  // A single HDR highlight must be tone-mapped before it contributes to the area average. If the
  // order is reversed, the 5x5 footprint becomes almost white instead of retaining 24 black cells.
  {
    std::vector<rgba_pixel_t> source_pixels(
      25,
      rgba_pixel_t {0.0f, 0.0f, 0.0f, 1.0f}
    );
    source_pixels[12] = {100.0f, 100.0f, 100.0f, 1.0f};
    std::vector<float> model_output;
    ASSERT_TRUE(run_case(5, 5, 1, 1, source_pixels, model_output, 2u));
    const auto mapped_highlight = depth_color_reference(source_pixels[12], 2u);
    for (UINT channel = 0; channel < 3u; ++channel) {
      const float actual = reconstructed_channel(model_output, 1u, 0u, channel);
      EXPECT_NEAR(actual, mapped_highlight[channel] / 25.0f, 6e-6f);
      EXPECT_LT(actual, 0.05f);
    }
  }

  // HDR capture is linear scRGB. The model input must use luminance-preserving Reinhard,
  // optional uniform peak normalization, and then the same sRGB OETF.
  {
    const std::vector<rgba_pixel_t> source_pixels {
      rgba_pixel_t {0.6f, 0.3f, 0.15f, 1.0f},
      rgba_pixel_t {-0.5f, 4.0f, 1.0f, 1.0f},
    };
    std::vector<float> model_output;
    ASSERT_TRUE(run_case(
      2,
      1,
      2,
      1,
      source_pixels,
      model_output,
      static_cast<std::uint32_t>(models::input_color_space::scrgb_hdr)
    ));
    for (UINT pixel = 0; pixel < 2u; ++pixel) {
      const auto expected = depth_color_reference(source_pixels[pixel], 2u);
      for (UINT channel = 0; channel < 3u; ++channel) {
        const float actual = reconstructed_channel(model_output, 2u, pixel, channel);
        EXPECT_TRUE(std::isfinite(actual));
        EXPECT_NEAR(actual, expected[channel], 4e-6f);
      }
    }
  }

  // Downsampling must replicate the resized boundary cell, not sample the outermost source pixel.
  // The first source column deliberately differs from the point/area sample of the first content
  // cell, so this catches source-edge padding that the upsampling case above cannot distinguish.
  {
    std::vector<rgba_pixel_t> source_pixels;
    source_pixels.reserve(32u);
    for (UINT y = 0u; y < 4u; ++y) {
      for (UINT x = 0u; x < 8u; ++x) {
        const float value = static_cast<float>(y * 8u + x) / 32.0f;
        source_pixels.push_back({value, 1.0f - value, value * 0.5f, 1.0f});
      }
    }
    std::vector<float> model_output;
    std::vector<std::uint32_t> exclusion;
    constexpr UINT target_width = 6u;
    constexpr UINT target_height = 4u;
    constexpr models::depth_tensor_content_rect_t content {1u, 1u, 5u, 3u};
    ASSERT_TRUE(run_case(
      8u, 4u, target_width, target_height, source_pixels,
      model_output, 0u,
      content, &exclusion
    ));
    constexpr UINT target_texels = target_width * target_height;
    ASSERT_EQ(model_output.size(), 3u * target_texels);
    ASSERT_EQ(exclusion.size(), target_texels);
    for (UINT y = 0u; y < target_height; ++y) {
      for (UINT x = 0u; x < target_width; ++x) {
        const UINT index = y * target_width + x;
        const bool admitted = x >= content.left && x < content.right &&
                              y >= content.top && y < content.bottom;
        EXPECT_EQ(exclusion[index], admitted ? 0u : 1u) << x << ',' << y;
        if (admitted) {
          continue;
        }
        const UINT source_x = std::clamp(x, content.left, content.right - 1u);
        const UINT source_y = std::clamp(y, content.top, content.bottom - 1u);
        const UINT source_index = source_y * target_width + source_x;
        for (UINT channel = 0u; channel < 3u; ++channel) {
          const UINT channel_offset = channel * target_texels;
          EXPECT_EQ(
            std::bit_cast<std::uint32_t>(model_output[channel_offset + index]),
            std::bit_cast<std::uint32_t>(model_output[channel_offset + source_index])
          ) << x << ',' << y << " channel " << channel;
        }
      }
    }
  }

  // Direct ROI sampling must reproduce the prior same-format crop texture bit for bit. The
  // outside sentinel is deliberately extreme, and the padded content rectangle exercises the
  // canonical full-grid edge-clamp path used by the sole fused runtime producer.
  {
    constexpr UINT full_width = 10u;
    constexpr UINT full_height = 9u;
    constexpr models::depth_source_rect_t roi {2u, 3u, 8u, 8u};
    constexpr UINT roi_width = roi.right - roi.left;
    constexpr UINT roi_height = roi.bottom - roi.top;
    constexpr UINT target_width = 4u;
    constexpr UINT target_height = 4u;
    constexpr models::depth_tensor_content_rect_t content {0u, 1u, 4u, 3u};
    std::vector<rgba_pixel_t> full_source(
      static_cast<std::size_t>(full_width) * full_height,
      rgba_pixel_t {37.0f, -19.0f, 83.0f, 1.0f}
    );
    std::vector<rgba_pixel_t> cropped_source;
    cropped_source.reserve(static_cast<std::size_t>(roi_width) * roi_height);
    for (UINT y = roi.top; y < roi.bottom; ++y) {
      for (UINT x = roi.left; x < roi.right; ++x) {
        rgba_pixel_t pixel {
          static_cast<float>(3u * x + 5u * y) / 97.0f,
          static_cast<float>(7u * x + 2u * y) / 101.0f,
          static_cast<float>(x + 11u * y) / 109.0f,
          1.0f,
        };
        full_source[static_cast<std::size_t>(y) * full_width + x] = pixel;
        cropped_source.push_back(pixel);
      }
    }

    for (const std::uint32_t color_mode : {0u, 1u, 2u}) {
      std::vector<float> crop_model;
      std::vector<std::uint32_t> crop_exclusion;
      std::vector<float> direct_model;
      std::vector<std::uint32_t> direct_exclusion;
      ASSERT_TRUE(run_case(
        roi_width, roi_height, target_width, target_height, cropped_source,
        crop_model, color_mode, content, &crop_exclusion
      ));
      ASSERT_TRUE(run_case(
        full_width, full_height, target_width, target_height, full_source,
        direct_model, color_mode, content, &direct_exclusion, roi
      ));
      ASSERT_EQ(direct_model.size(), crop_model.size());
      EXPECT_EQ(direct_exclusion, crop_exclusion);
      for (std::size_t index = 0u; index < crop_model.size(); ++index) {
        EXPECT_EQ(
          std::bit_cast<std::uint32_t>(direct_model[index]),
          std::bit_cast<std::uint32_t>(crop_model[index])
        ) << "model index=" << index << " color_mode=" << color_mode;
      }
    }
  }
}
