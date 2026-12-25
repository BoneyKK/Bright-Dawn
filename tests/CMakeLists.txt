# Test support: a synthetic ROM builder and reference encoders. No game data is
# involved; every ROM the tests use is generated here.
add_library(bd_test_support STATIC codecs.cpp nitro_writer.cpp rom_builder.cpp)
target_include_directories(bd_test_support PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(bd_test_support PUBLIC bd_rom)

add_executable(bd_tests
  test_main.cpp
  test_assets.cpp
  test_audio.cpp
  test_sdat.cpp
  test_checksum.cpp
  test_machine_code_changes.cpp
  test_machine_interrupts.cpp
  test_compression.cpp
  test_arm9_bus.cpp
  test_arm9_io.cpp
  test_bios.cpp
  test_cartridge.cpp
  test_dma.cpp
  test_display.cpp
  test_display_engine.cpp
  test_geometry_engine.cpp
  test_geometry_lighting.cpp
  test_geometry_polygons.cpp
  test_scene_blend.cpp
  test_frame_rate.cpp
  test_polygon_outline.cpp
  test_polygon_renderer.cpp
  test_texture_filter.cpp
  test_console.cpp
  test_program.cpp
  test_save_keeper.cpp
  test_save_memory.cpp
  test_sequence_player.cpp
  test_sound_driver.cpp
  test_sound_hardware.cpp
  test_sound_interpolation.cpp
  test_second_processor.cpp
  test_problem_report.cpp
  test_save_summary.cpp
  test_update_check.cpp
  test_music_download.cpp
  test_asset_dump.cpp
  test_workers.cpp
  test_frame_pipe.cpp
  test_pixel_kernels.cpp
  ${PROJECT_SOURCE_DIR}/src/app/frame_packet.cpp
  test_opening_skip.cpp
  test_stick_walk.cpp
  test_settings.cpp
  test_system_control.cpp
  test_timing.cpp
  test_user_settings.cpp
  test_video_memory.cpp
  test_font.cpp
  test_export.cpp
  test_png_reader.cpp
  test_model.cpp
  test_skeletal_animation.cpp
  test_sound_files.cpp
  test_texture_set.cpp
  test_texture_paint.cpp
  test_formats.cpp
  test_debug_tools.cpp
  test_frame_log.cpp
  test_frontend.cpp
  test_wide_hud.cpp
  test_title_logo.cpp
  test_keypad.cpp
  test_log.cpp
  test_math_unit.cpp
  test_mods.cpp
  test_narc.cpp
  test_pack.cpp
  test_rom.cpp
)
target_compile_definitions(bd_tests PRIVATE BD_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(bd_tests PRIVATE bd_test_support bd_mods bd_audio bd_platform bd_nds bd_gfx bd_input bd_game bd_ui bd_assets bd_game_files bd_debug bd_asset_dump)
add_test(NAME unit COMMAND bd_tests)

# End-to-end checks of the command-line tool against a generated ROM.
add_executable(make_test_rom make_test_rom.cpp)
target_link_libraries(make_test_rom PRIVATE bd_test_support)

set(BD_TEST_DIR ${CMAKE_CURRENT_BINARY_DIR}/cli)
add_test(NAME cli_make_rom
  COMMAND make_test_rom ${BD_TEST_DIR}/dark_dawn_like.nds ${BD_TEST_DIR}/other_game.nds
    ${BD_TEST_DIR}/with_3d_files.nds)
set_tests_properties(cli_make_rom PROPERTIES FIXTURES_SETUP test_roms)

function(bd_cli_test name)
  add_test(NAME ${name} COMMAND bdtool ${ARGN})
  set_tests_properties(${name} PROPERTIES FIXTURES_REQUIRED test_roms)
endfunction()

# Every report must name the build that produced it.
bd_cli_test(cli_reports_its_build info ${BD_TEST_DIR}/dark_dawn_like.nds)
set_tests_properties(cli_reports_its_build PROPERTIES
  PASS_REGULAR_EXPRESSION "bdtool [0-9]+[.][0-9]+[.][0-9]+-[a-z0-9.]+( [(][0-9a-f]+[)])?\nFile:")

bd_cli_test(cli_validate validate ${BD_TEST_DIR}/dark_dawn_like.nds)
set_tests_properties(cli_validate PROPERTIES PASS_REGULAR_EXPRESSION "OK: Golden Sun: Dark Dawn")

bd_cli_test(cli_validate_other_game validate ${BD_TEST_DIR}/other_game.nds)
set_tests_properties(cli_validate_other_game PROPERTIES
  WILL_FAIL FALSE PASS_REGULAR_EXPRESSION "not Golden Sun: Dark Dawn")

bd_cli_test(cli_validate_missing validate ${BD_TEST_DIR}/does_not_exist.nds)
set_tests_properties(cli_validate_missing PROPERTIES PASS_REGULAR_EXPRESSION "does not exist")

bd_cli_test(cli_info info ${BD_TEST_DIR}/dark_dawn_like.nds)
set_tests_properties(cli_info PROPERTIES PASS_REGULAR_EXPRESSION "Compressed:   yes")

bd_cli_test(cli_list list ${BD_TEST_DIR}/dark_dawn_like.nds)
set_tests_properties(cli_list PROPERTIES PASS_REGULAR_EXPRESSION "data/model/hero.nsbmd")

bd_cli_test(cli_survey survey ${BD_TEST_DIR}/dark_dawn_like.nds)
set_tests_properties(cli_survey PROPERTIES PASS_REGULAR_EXPRESSION "LZ10 > NSBMD")

# The survey must look through 0x40 compression and into archives.
bd_cli_test(cli_survey_archives survey ${BD_TEST_DIR}/dark_dawn_like.nds)
set_tests_properties(cli_survey_archives PROPERTIES
  PASS_REGULAR_EXPRESSION "2 archive.s. opened, 4 member.s..*LZ40 > NSBTX +1 ")

bd_cli_test(cli_survey_layers survey ${BD_TEST_DIR}/dark_dawn_like.nds)
set_tests_properties(cli_survey_layers PROPERTIES
  PASS_REGULAR_EXPRESSION "LZ40 > LZ40 > NSBTX +1 ")

# Overlays stored as LZ40 without a flag in the overlay table must be decoded.
bd_cli_test(cli_info_overlays info ${BD_TEST_DIR}/dark_dawn_like.nds)
set_tests_properties(cli_info_overlays PROPERTIES
  PASS_REGULAR_EXPRESSION "2 LZ40, 1 BLZ, 2 uncompressed.*5 of 5 decode to exactly")

bd_cli_test(cli_extract extract ${BD_TEST_DIR}/dark_dawn_like.nds --code --out ${BD_TEST_DIR}/out)
set_tests_properties(cli_extract PROPERTIES PASS_REGULAR_EXPRESSION "Wrote [0-9]+ file"
  FIXTURES_SETUP extracted_code)

# Only the program code: what the game builder needs, and none of the files.
bd_cli_test(cli_extract_code_only extract ${BD_TEST_DIR}/dark_dawn_like.nds --code-only --out ${BD_TEST_DIR}/code_only)
set_tests_properties(cli_extract_code_only PROPERTIES PASS_REGULAR_EXPRESSION "Wrote [0-9]+ file"
  FIXTURES_SETUP code_only)
add_test(NAME cli_extract_code_only_has_code
  COMMAND ${CMAKE_COMMAND} -E cat ${BD_TEST_DIR}/code_only/code/manifest.txt)
set_tests_properties(cli_extract_code_only_has_code PROPERTIES FIXTURES_REQUIRED code_only
  PASS_REGULAR_EXPRESSION "arm9 load=0x")
add_test(NAME cli_extract_code_only_has_no_files
  COMMAND ${CMAKE_COMMAND} -DPATH=${BD_TEST_DIR}/code_only/files -P ${CMAKE_CURRENT_SOURCE_DIR}/expect_absent.cmake)
set_tests_properties(cli_extract_code_only_has_no_files PROPERTIES FIXTURES_REQUIRED code_only)
bd_cli_test(cli_extract_code_only_takes_no_names extract ${BD_TEST_DIR}/dark_dawn_like.nds --code-only
  --out ${BD_TEST_DIR}/code_only_named data/model/hero.nsbmd)
set_tests_properties(cli_extract_code_only_takes_no_names PROPERTIES PASS_REGULAR_EXPRESSION "takes no file names")

# The code manifest written next to the extracted program files.
add_test(NAME cli_extract_manifest
  COMMAND ${CMAKE_COMMAND} -E cat ${BD_TEST_DIR}/out/code/manifest.txt)
set_tests_properties(cli_extract_manifest PROPERTIES FIXTURES_REQUIRED extracted_code
  PASS_REGULAR_EXPRESSION "arm9 load=0x02000000 entry=0x02000800 file=arm9.bin.*arm7 load=0x02380000 entry=0x02380000.*overlay9 id=2 load=0x02180000 size=1792 bss=256 init_start=0x02180000 init_end=0x02180004 file=overlay9_0002.bin.*bios9 load=0xffff0000 entry=0xffff0018 file=bios9.bin")

bd_cli_test(cli_extract_missing_path extract ${BD_TEST_DIR}/dark_dawn_like.nds
  --out ${BD_TEST_DIR}/out no/such/file.bin)
set_tests_properties(cli_extract_missing_path PROPERTIES
  PASS_REGULAR_EXPRESSION "no such file in the ROM")

# The game's textures, models and sounds as files other programs open.
bd_cli_test(cli_export export ${BD_TEST_DIR}/with_3d_files.nds / ${BD_TEST_DIR}/exported)
set_tests_properties(cli_export PROPERTIES FIXTURES_SETUP exported
  PASS_REGULAR_EXPRESSION "6 texture.s.\n +6 model.s. with 4 animation.s.\n +2 sampled sound.s. and 1 stream.*for your own use only")
add_test(NAME cli_export_says_whose_it_is
  COMMAND ${CMAKE_COMMAND} -E cat "${BD_TEST_DIR}/exported/READ ME.txt")
set_tests_properties(cli_export_says_whose_it_is PROPERTIES FIXTURES_REQUIRED exported
  PASS_REGULAR_EXPRESSION "for your own use only. Do not share them")
bd_cli_test(cli_export_missing_path export ${BD_TEST_DIR}/with_3d_files.nds no/such ${BD_TEST_DIR}/exported_none)
set_tests_properties(cli_export_missing_path PROPERTIES PASS_REGULAR_EXPRESSION "no such file or folder in the ROM")
bd_cli_test(cli_export_needs_a_folder export ${BD_TEST_DIR}/with_3d_files.nds /)
set_tests_properties(cli_export_needs_a_folder PROPERTIES PASS_REGULAR_EXPRESSION "a folder to write to")

# Which files a mod replaces, and what of it is not used.
file(WRITE ${BD_TEST_DIR}/mods/signs/mod.ini "name = Signs\nversion = 1.0\n")
file(WRITE ${BD_TEST_DIR}/mods/signs/files/readme.txt "hello from a mod")
file(WRITE ${BD_TEST_DIR}/mods/wrong/files/no/such.bin "x")
bd_cli_test(cli_mods mods ${BD_TEST_DIR}/dark_dawn_like.nds ${BD_TEST_DIR}/mods)
set_tests_properties(cli_mods PROPERTIES
  PASS_REGULAR_EXPRESSION "no/such.bin is not used: the game has no such file.*readme.txt: 16 bytes from Signs in place of 5.*1 file.s. replaced, 1 problem")
bd_cli_test(cli_mods_one mods ${BD_TEST_DIR}/dark_dawn_like.nds ${BD_TEST_DIR}/mods/signs)
set_tests_properties(cli_mods_one PROPERTIES PASS_REGULAR_EXPRESSION "1 file.s. replaced, 0 problem")

# The members of archives, as `extract --members` lays them out, are a mod.
bd_cli_test(cli_extract_members extract ${BD_TEST_DIR}/dark_dawn_like.nds --members --out ${BD_TEST_DIR}/members
  model/hero.cbarc model/packed.narc)
set_tests_properties(cli_extract_members PROPERTIES PASS_REGULAR_EXPRESSION "Wrote 4 file" FIXTURES_SETUP extracted_members)
bd_cli_test(cli_mods_members mods ${BD_TEST_DIR}/dark_dawn_like.nds ${BD_TEST_DIR}/members)
set_tests_properties(cli_mods_members PROPERTIES FIXTURES_REQUIRED extracted_members
  PASS_REGULAR_EXPRESSION "model/packed.narc/0000.bin: 124 bytes.*2 file.s. replaced, 0 problem")

bd_cli_test(cli_pack pack lz40 ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt ${BD_TEST_DIR}/packed.lz)
set_tests_properties(cli_pack PROPERTIES PASS_REGULAR_EXPRESSION "bytes, [0-9]+ before"
  FIXTURES_REQUIRED no_packed_file FIXTURES_SETUP packed_file)
add_test(NAME cli_pack_clean COMMAND ${CMAKE_COMMAND} -E rm -f ${BD_TEST_DIR}/packed.lz)
set_tests_properties(cli_pack_clean PROPERTIES FIXTURES_SETUP no_packed_file)
bd_cli_test(cli_pack_does_not_overwrite pack lz40 ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt ${BD_TEST_DIR}/packed.lz)
set_tests_properties(cli_pack_does_not_overwrite PROPERTIES PASS_REGULAR_EXPRESSION "is there already"
  FIXTURES_REQUIRED packed_file)
bd_cli_test(cli_pack_unknown pack zip ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt ${BD_TEST_DIR}/packed.zip)
set_tests_properties(cli_pack_unknown PROPERTIES PASS_REGULAR_EXPRESSION "unknown compression: zip")

# The boot trace on the synthetic ROM, whose "program" is generated bytes: it
# must load, run to its limit or to something unimplemented, and report.
bd_cli_test(cli_boot_rom boot ${BD_TEST_DIR}/dark_dawn_like.nds --instructions 2000)
set_tests_properties(cli_boot_rom PROPERTIES
  PASS_REGULAR_EXPRESSION "Program: ARM9 [0-9]+ bytes at 0x02000000, entry 0x02000800, 5 overlays, header available.*Stopped: .*Cartridge: inserted")

# The same from the directory `extract --code` wrote.
bd_cli_test(cli_boot_directory boot ${BD_TEST_DIR}/out/code --instructions 2000)
set_tests_properties(cli_boot_directory PROPERTIES FIXTURES_REQUIRED extracted_code
  PASS_REGULAR_EXPRESSION "Program: ARM9 [0-9]+ bytes at 0x02000000, entry 0x02000800, 5 overlays, header not available.*Stopped: .*Cartridge: none")

bd_cli_test(cli_boot_missing boot ${BD_TEST_DIR}/does_not_exist.nds)
set_tests_properties(cli_boot_missing PROPERTIES PASS_REGULAR_EXPRESSION "does not exist")

add_subdirectory(guest)

# The window program starts and names its build. (What it shows is checked
# through the libraries it is made of; opening a window needs a screen.)
if(TARGET bright-dawn)
  add_test(NAME app_reports_its_build COMMAND bright-dawn --version)
  set_tests_properties(app_reports_its_build PROPERTIES
    PASS_REGULAR_EXPRESSION "^bright-dawn [0-9]+[.][0-9]+[.][0-9]+-[a-z0-9.]+( [(][0-9a-f]+[)])?\n$")
endif()

# The graphics hardware's 3D drawing against the processor's, on a Vulkan
# device if there is one (else skipped).
if(BD_BUILD_APP)
  add_executable(bd_gpu_tests test_main.cpp test_hardware_3d.cpp test_frame_overlay.cpp test_music_fetch.cpp
    test_launcher.cpp)
  target_link_libraries(bd_gpu_tests PRIVATE bd_test_support bd_app)
  # It loads the system's Vulkan driver, so it must use the system's C
  # library, as the window does (BD_STATIC_RUNTIME).
  set_target_properties(bd_gpu_tests PROPERTIES BD_SYSTEM_LIBC ON)
  # In parts, each a program of its own: a software Vulkan device keeps so
  # much mapped for all the pipelines of all the tests that one program came
  # near the system's limit (vm.max_map_count), and now and then crashed.
  foreach(part RANGE 1 3)
    add_test(NAME gpu_${part} COMMAND bd_gpu_tests --part ${part}/3)
    set_tests_properties(gpu_${part} PROPERTIES SKIP_RETURN_CODE 77)
  endforeach()
endif()

# A 3D scene dumped from the game (bright-dawn --dump-3d), drawn by the
# processor and the graphics hardware and compared. Not a test: it needs a
# dump, which holds the game's textures and is never in the repository.
if(BD_BUILD_APP)
  add_executable(bd_scene_check scene_check.cpp)
  target_link_libraries(bd_scene_check PRIVATE bd_app)
  set_target_properties(bd_scene_check PROPERTIES BD_SYSTEM_LIBC ON)
endif()
