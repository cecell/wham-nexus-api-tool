cmake_minimum_required(VERSION 3.21)

# One self-contained program on each system. Windows: static CRT, so it runs without the Visual C++
# redistributable. Linux: vcpkg's static libraries (x64-linux), and with NAT_STATIC_LIBSTDCXX libstdc++ and
# libgcc linked in too, so the binary needs only glibc. The triplet has to be chosen before project().
if("$ENV{OS}" STREQUAL "Windows_NT")
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    set(VCPKG_TARGET_TRIPLET "x64-windows-static" CACHE STRING "")
else()
    set(VCPKG_TARGET_TRIPLET "x64-linux" CACHE STRING "")
endif()

# The one place for the version: the program and the release workflow both read it from here.
project(nexus_api_tool VERSION 0.5.2 LANGUAGES CXX)

find_package(nlohmann_json CONFIG REQUIRED)

# Everything OS-specific is in src/platform_*.cpp, behind src/platform.h.
if(WIN32)
    add_executable(nexus-api-tool src/main.cpp src/platform_win.cpp)
else()
    add_executable(nexus-api-tool src/main.cpp src/platform_posix.cpp)
endif()
target_compile_features(nexus-api-tool PRIVATE cxx_std_17)
target_compile_definitions(nexus-api-tool PRIVATE APP_VERSION="${PROJECT_VERSION}")
if(MSVC)
    target_compile_definitions(nexus-api-tool PRIVATE UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(nexus-api-tool PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(nexus-api-tool PRIVATE -Wall -Wextra)
endif()
target_link_libraries(nexus-api-tool PRIVATE nlohmann_json::nlohmann_json)
if(WIN32)
    target_link_libraries(nexus-api-tool PRIVATE winhttp advapi32 bcrypt)
else()
    # libcurl for HTTP (OpenSSL for TLS) and OpenSSL's libcrypto for MD5, both from vcpkg.
    find_package(CURL CONFIG REQUIRED)
    find_package(OpenSSL REQUIRED)
    target_link_libraries(nexus-api-tool PRIVATE CURL::libcurl OpenSSL::Crypto)
    option(NAT_STATIC_LIBSTDCXX "Link libstdc++ and libgcc statically (release builds)" OFF)
    if(NAT_STATIC_LIBSTDCXX)
        target_link_options(nexus-api-tool PRIVATE -static-libstdc++ -static-libgcc)
    endif()
endif()

# Tests run the exe through tests/run_case.cmake, which checks the exit code, stdout and stderr separately.
# Every test gets its own data folder (log, state, lock, settings) under the build folder, a dummy API key, and a
# replay file instead of the network: a request that no rule answers fails, so no test can reach Nexus Mods.
enable_testing()
set(RUN_CASE ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_case.cmake)
set(TESTS ${CMAKE_CURRENT_SOURCE_DIR}/tests)
set(TEST_DATA ${CMAKE_CURRENT_BINARY_DIR}/test_data)
set(TEST_WORK ${CMAKE_CURRENT_BINARY_DIR}/test_work)
# nat_test(<name> [EXIT n] [OUT re] [ERR re] [NOT_OUT re] [NOT_ERR re] [OUT_EMPTY] [REPLAY file] [DATA folder] [KEEP_DATA]
#          [COPY src=>dst..] [PRE args..] [FILE_MATCH path=>re..] [FILE_NOT_MATCH path=>re..] [FILE_ABSENT path..] ARGS args..)
# <empty> in ARGS or PRE is an empty argument. A test's data folder is ${TEST_DATA}/<name> unless DATA names another.
function(nat_test name)
    cmake_parse_arguments(PARSE_ARGV 1 T "KEEP_DATA;OUT_EMPTY" "EXIT;OUT;ERR;NOT_OUT;NOT_ERR;REPLAY;DATA"
                          "ARGS;PRE;COPY;FILE_MATCH;FILE_NOT_MATCH;FILE_SMALLER;FILE_ABSENT")
    if(NOT DEFINED T_EXIT)
        set(T_EXIT 0)
    endif()
    if(NOT DEFINED T_REPLAY)
        set(T_REPLAY ${TESTS}/replay/offline.json)
    endif()
    if(NOT DEFINED T_DATA)
        set(T_DATA ${name})
    endif()
    string(JOIN "^^" args ${T_ARGS})
    set(defs "-DEXE=$<TARGET_FILE:nexus-api-tool>" "-DARGS=${args}" "-DEXPECT_EXIT=${T_EXIT}")
    foreach(k OUT ERR NOT_OUT NOT_ERR)
        if(DEFINED T_${k})
            list(APPEND defs "-D${k}=${T_${k}}")
        endif()
    endforeach()
    foreach(k PRE COPY FILE_MATCH FILE_NOT_MATCH FILE_SMALLER FILE_ABSENT)
        if(DEFINED T_${k})
            string(JOIN "^^" v ${T_${k}})
            list(APPEND defs "-D${k}=${v}")
        endif()
    endforeach()
    foreach(k KEEP_DATA OUT_EMPTY)
        if(T_${k})
            list(APPEND defs "-D${k}=1")
        endif()
    endforeach()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${RUN_CASE})
    set_tests_properties(${name} PROPERTIES ENVIRONMENT
        "NEXUS_API_TOOL_DATA_DIR=${TEST_DATA}/${T_DATA};NEXUS_API_KEY=test-key-not-real;NEXUS_API_TOOL_REPLAY=${T_REPLAY}")
endfunction()

# Command line
nat_test(version OUT "nexus-api-tool ${PROJECT_VERSION}" ARGS --version)
nat_test(help OUT "USAGE" ARGS --help)
nat_test(unknown_command EXIT 2 ERR "unknown command nope" OUT_EMPTY ARGS nope 1)
nat_test(bad_mod_id EXIT 2 ERR "the mod id must be a number" ARGS files abc)
nat_test(missing_dest EXIT 2 ERR "dl-file needs --dest" ARGS dl-file 790 937)
nat_test(limit_too_high EXIT 2 ERR "--limit must be 1 to 200" ARGS dependents 266 --limit 201)
nat_test(limit_zero EXIT 2 ERR "--limit must be 1 to 200" ARGS dependents 266 --limit 0)
nat_test(limit_wrong_command EXIT 2 ERR "only apply to reqs, dependents and list-mods" ARGS files 266 --limit 5)
nat_test(set_desc_needs_file EXIT 2 ERR "set-desc needs --file" ARGS set-desc 266)
nat_test(save_desc_needs_dest EXIT 2 ERR "save-desc needs --dest" ARGS save-desc 266)
nat_test(upload_needs_name EXIT 2 ERR "upload-file needs --name and --file-version" ARGS upload-file 266 --file x.7z)
nat_test(option_wrong_command EXIT 2 ERR "--file doesn't apply to desc" ARGS desc 266 --file x)
nat_test(list_mods_needs_user EXIT 2 ERR "list-mods needs a user name" ARGS list-mods)
nat_test(help_rate_limits OUT "Cloudflare may impose a limit of 4/hour" ARGS --help)
nat_test(help_verbose OUT "CALLS PER RUN" ARGS --help --verbose)
nat_test(usage_report OUT "Upload limits are handled by Cloudflare" ARGS --usage)
nat_test(usage_alias_limit OUT "\"window\": \"last hour\"" ARGS --limit)
nat_test(usage_per_minute OUT "\"window\": \"last minute\"" ARGS --rates --per min)
nat_test(usage_per_bad EXIT 2 ERR "--per takes s, sec, second" ARGS --usage --per week)
nat_test(usage_no_command EXIT 2 ERR "runs on its own, without a command" ARGS desc 266 --usage)
nat_test(interval_bad EXIT 2 ERR "--interval must be a number of seconds" ARGS desc 266 --interval -1)
nat_test(verbose_wrong_place EXIT 2 ERR "--verbose goes with --help or --usage" ARGS desc 266 --verbose)
nat_test(list_not_for_writes EXIT 2 ERR "doesn't run from --list" ARGS set-desc --list x.txt --file y.txt)
nat_test(max_size_bad EXIT 2 ERR "--max-size must be a number of bytes" ARGS dl-file 790 937 --dest . --max-size 5XB)
nat_test(contents_needs_file EXIT 2 ERR "contents needs a mod id and a file number" ARGS contents 266)

# The test seams: the data folder override and the replay file
nat_test(data_dir_override OUT "nexus-api-tool-settings.json" ARGS settings --projects-root ${TEST_WORK}/projects
         FILE_MATCH "${TEST_DATA}/data_dir_override/nexus-api-tool-settings.json=>test_work.+projects")
nat_test(replay_no_rule EXIT 1 OUT_EMPTY ERR "no replay rule for GET https://api.nexusmods.com/v1/games/skyrimspecialedition/mods/266.json"
         ARGS desc 266)
nat_test(replay_desc OUT "\"name\": \"Replayed Mod\"" REPLAY ${TESTS}/replay/desc.json ARGS desc 266 --interval 0
         FILE_MATCH "${TEST_DATA}/replay_desc/replay-requests.jsonl=>mods/266.json"
                    "${TEST_DATA}/replay_desc/nexus-api-tool-usage.jsonl=>\"command\":\"desc\""
         FILE_NOT_MATCH "${TEST_DATA}/replay_desc/replay-requests.jsonl=>test-key-not-real"
                        "${TEST_DATA}/replay_desc/nexus-api-tool-usage.jsonl=>test-key-not-real")

# Description projects: offline, in a copy of tests/desc_root in the build folder.
set(DESC_ROOT ${CMAKE_CURRENT_BINARY_DIR}/desc_root)
add_test(NAME desc_setup COMMAND ${CMAKE_COMMAND} -E copy_directory ${TESTS}/desc_root ${DESC_ROOT})
set_tests_properties(desc_setup PROPERTIES FIXTURES_SETUP desc)
function(desc_test name)
    nat_test(${name} ${ARGN})
    set_tests_properties(${name} PROPERTIES FIXTURES_REQUIRED desc)
endfunction()
nat_test(desc_split OUT "\"part\": \"intro.install\"" ARGS desc-split --file ${TESTS}/desc_page.bbcode)
desc_test(desc_templates OUT "Needs the author variable" ARGS desc-templates --root ${DESC_ROOT})
desc_test(desc_init OUT "\"part\": \"credits\"" ARGS desc-init 1 --root ${DESC_ROOT} --from-file ${TESTS}/desc_page.bbcode --force)
desc_test(desc_build_page OUT "\"round_trip\": true" ARGS desc-build 1 --root ${DESC_ROOT} --out ${CMAKE_CURRENT_BINARY_DIR}/desc_page_built.bbcode)
set_tests_properties(desc_build_page PROPERTIES DEPENDS desc_init)
add_test(NAME desc_page_identical COMMAND ${CMAKE_COMMAND} -E compare_files --ignore-eol ${CMAKE_CURRENT_BINARY_DIR}/desc_page_built.bbcode ${TESTS}/desc_page.bbcode)
set_tests_properties(desc_page_identical PROPERTIES DEPENDS desc_build_page)
desc_test(desc_new OUT "\"template\": \"basic\"" ARGS desc-new 3 --root ${DESC_ROOT} --template basic --offline --force)
desc_test(desc_build_template OUT "\"round_trip\": true" ARGS desc-build 3 --root ${DESC_ROOT} --out ${CMAKE_CURRENT_BINARY_DIR}/desc_template_built.bbcode)
set_tests_properties(desc_build_template PROPERTIES DEPENDS desc_new)
add_test(NAME desc_template_identical COMMAND ${CMAKE_COMMAND} -E compare_files --ignore-eol ${CMAKE_CURRENT_BINARY_DIR}/desc_template_built.bbcode ${TESTS}/desc_expected_template.bbcode)
set_tests_properties(desc_template_identical PROPERTIES DEPENDS desc_build_template)
desc_test(desc_new_missing_var OUT "\"template\": \"byauthor\"" ARGS desc-new 4 --root ${DESC_ROOT} --template byauthor --offline --force)
desc_test(desc_build_missing_var EXIT 1 OUT_EMPTY ERR "not filled in: author" ARGS desc-build 4 --root ${DESC_ROOT})
set_tests_properties(desc_build_missing_var PROPERTIES DEPENDS desc_new_missing_var)
desc_test(desc_set_part OUT "\"part\": \"intro.install\"" ARGS desc-set 3 intro.install --root ${DESC_ROOT} --text "New install text.")
set_tests_properties(desc_set_part PROPERTIES DEPENDS desc_template_identical)
desc_test(desc_set_unknown EXIT 1 ERR "the parts are preamble, intro, intro.install, credits" ARGS desc-set 3 nope --root ${DESC_ROOT} --text x)
set_tests_properties(desc_set_unknown PROPERTIES DEPENDS desc_new)
nat_test(desc_new_needs_template EXIT 2 ERR "desc-new needs --template" ARGS desc-new 5 --root .)
nat_test(desc_set_needs_text EXIT 2 ERR "desc-set takes --file <path> or --text <text>" ARGS desc-set 5 intro --root .)

# This copy has no permissions command: it must stay an unknown command.
nat_test(no_permissions_command EXIT 2 OUT_EMPTY ERR "unknown command permissions" ARGS permissions 1)

# C1: an option that takes a value never takes the next --option as its value, and an empty value is refused.
# Nothing may be sent: the data folder must have no replay-requests.jsonl afterwards.
set(ARCHIVE ${TESTS}/fixtures/small.7z)
foreach(case version name note changelog)
    if(case STREQUAL "version")
        set(args upload-file 1 --file ${ARCHIVE} --name n --file-version --dry-run)
        set(opt --file-version)
    elseif(case STREQUAL "name")
        set(args upload-file 1 --file ${ARCHIVE} --name --dry-run --file-version 1.0)
        set(opt --name)
    elseif(case STREQUAL "note")
        set(args upload-file 1 --file ${ARCHIVE} --name n --file-version 1.0 --note --dry-run)
        set(opt --note)
    else()
        set(args upload-file 1 --file ${ARCHIVE} --name n --file-version 1.0 --changelog --dry-run)
        set(opt --changelog)
    endif()
    nat_test(option_eats_dry_run_${case} EXIT 2 OUT_EMPTY ERR "${opt} needs a value" REPLAY ${TESTS}/replay/v3_mod.json ARGS ${args}
             FILE_ABSENT ${TEST_DATA}/option_eats_dry_run_${case}/replay-requests.jsonl)
endforeach()
nat_test(option_eats_dry_run_backup_dir EXIT 2 OUT_EMPTY ERR "--backup-dir needs a value" REPLAY ${TESTS}/replay/v3_mod.json
         ARGS set-desc 1 --file ${TESTS}/desc_page.bbcode --backup-dir --dry-run
         FILE_ABSENT ${TEST_DATA}/option_eats_dry_run_backup_dir/replay-requests.jsonl)
nat_test(option_empty_version EXIT 2 OUT_EMPTY ERR "--file-version needs a value" REPLAY ${TESTS}/replay/v3_mod.json
         ARGS upload-file 1 --file ${ARCHIVE} --name n --file-version <empty> --dry-run
         FILE_ABSENT ${TEST_DATA}/option_empty_version/replay-requests.jsonl)
nat_test(option_empty_note EXIT 2 OUT_EMPTY ERR "--note needs a value" REPLAY ${TESTS}/replay/v3_mod.json
         ARGS upload-file 1 --file ${ARCHIVE} --name n --file-version 1.0 --note <empty> --dry-run
         FILE_ABSENT ${TEST_DATA}/option_empty_note/replay-requests.jsonl)
nat_test(option_value_last EXIT 2 OUT_EMPTY ERR "--file-version needs a value" ARGS upload-file 1 --file ${ARCHIVE} --name n --file-version)
# --option=value passes a value that starts with --; the dry run makes only the GET.
nat_test(option_equals_value OUT "\"dry_run\": true" REPLAY ${TESTS}/replay/v3_mod.json
         ARGS upload-file 1 --file ${ARCHIVE} --name n --file-version=1.0 --note=--see-the-readme-- --dry-run --interval 0
         FILE_MATCH "${TEST_DATA}/option_equals_value/replay-requests.jsonl=>GET"
         FILE_NOT_MATCH "${TEST_DATA}/option_equals_value/replay-requests.jsonl=>POST|PATCH|PUT")

# I2: a failure after the file was created must still say (stdout JSON and stderr) that the file WAS uploaded.
set(UPLOAD_ARGS upload-file 1 --file ${ARCHIVE} --name n --file-version 1.0 --changelog "Fixed a thing" --interval 0)
nat_test(upload_changelog_fails EXIT 1 REPLAY ${TESTS}/replay/upload_changelog_fails.json ARGS ${UPLOAD_ARGS}
         OUT "\"uploaded\": true.*file-uuid-9.*\"changelog_added\": false" ERR "WAS uploaded.*file-uuid-9.*Don't run upload-file again")
nat_test(upload_changelog_throttled EXIT 3 REPLAY ${TESTS}/replay/upload_changelog_throttled.json ARGS ${UPLOAD_ARGS}
         OUT "\"uploaded\": true.*\"rate_limited_by\": \"Cloudflare\".*\"retry_after\": 77" ERR "WAS uploaded")
# The upload's MD5, as hex in the JSON body and as base64 in the Content-MD5 header (tests/fixtures/small.7z).
nat_test(upload_md5 EXIT 1 REPLAY ${TESTS}/replay/upload_changelog_fails.json ARGS ${UPLOAD_ARGS}
         FILE_MATCH "${TEST_DATA}/upload_md5/replay-requests.jsonl=>md5[^0-9a-f]+a62f430f5cea2b27dc0776d644e81648"
                    "${TEST_DATA}/upload_md5/replay-requests.jsonl=>content_md5[^A-Za-z0-9]+pi9DD1zqKyfcB3bWROgWSA==")
nat_test(upload_create_fails EXIT 1 REPLAY ${TESTS}/replay/upload_create_fails.json ARGS ${UPLOAD_ARGS}
         OUT "\"uploaded\": false.*\"upload_id\": \"up-1\"" ERR "up-1.*no file was created")

# I1: desc-pull --write takes only the parts that changed on the page, keeps template expressions, titles and file
# names in the other parts, and backs up what it overwrites.
set(PULL_ROOT ${TEST_WORK}/pull_root)
set(PULL_PROJECT ${PULL_ROOT}/skyrimspecialedition/3)
nat_test(desc_pull_keeps_templates REPLAY ${TESTS}/replay/pull_install_changed.json
         COPY "${TESTS}/desc_root=>${PULL_ROOT}" PRE desc-new 3 --root ${PULL_ROOT} --template basic --offline --force
         ARGS desc-pull 3 --root ${PULL_ROOT} --write --interval 0
         OUT "\"written\": .*\"intro.install\".*\"backup\""
         FILE_MATCH "${PULL_PROJECT}/intro.install.bbcode=>Vortex or MO2" "${PULL_PROJECT}/preamble.bbcode=>{{name}}.* - {{tagline}}"
                    "${PULL_PROJECT}/intro.bbcode=>{{name}} does things" "${PULL_PROJECT}/credits.bbcode=>{{> credits}}"
                    "${PULL_PROJECT}/page.json=>About {{name}}" "${PULL_PROJECT}/.nat/last_pushed.bbcode=>Vortex or MO2")
nat_test(desc_pull_templated_refused EXIT 1 ERR "template expressions.*credits" REPLAY ${TESTS}/replay/pull_credits_changed.json
         COPY "${TESTS}/desc_root=>${TEST_WORK}/pull_root2" PRE desc-new 3 --root ${TEST_WORK}/pull_root2 --template basic --offline --force
         ARGS desc-pull 3 --root ${TEST_WORK}/pull_root2 --write --interval 0
         FILE_MATCH "${TEST_WORK}/pull_root2/skyrimspecialedition/3/credits.bbcode=>{{> credits}}")
# M4: a failed read-back after the PATCH still records what was pushed, so the next push isn't refused.
set(PUSH_ROOT ${TEST_WORK}/push_root)
nat_test(desc_push_readback_fails EXIT 1 ERR "maintenance" REPLAY ${TESTS}/replay/push_readback_fails.json
         COPY "${TESTS}/desc_root=>${PUSH_ROOT}" "${TESTS}/fixtures/old_text_snapshot.bbcode=>${PUSH_ROOT}/skyrimspecialedition/3/.nat/last_pushed.bbcode"
         PRE desc-new 3 --root ${PUSH_ROOT} --template basic --offline --force
         ARGS desc-push 3 --root ${PUSH_ROOT} --interval 0
         FILE_MATCH "${PUSH_ROOT}/skyrimspecialedition/3/.nat/last_pushed.bbcode=>Test Mod does things"
                    "${TEST_DATA}/desc_push_readback_fails/replay-requests.jsonl=>PATCH")

# I3: a missing partial is named in the error (it used to recurse into "partials include each other more than 10 deep").
nat_test(desc_build_missing_partial EXIT 1 OUT_EMPTY ERR "not filled in: partial nosuch" NOT_ERR "deep"
         COPY "${TESTS}/desc_root=>${TEST_WORK}/partial_root" PRE desc-new 6 --root ${TEST_WORK}/partial_root --template nopartial --offline --force
         ARGS desc-build 6 --root ${TEST_WORK}/partial_root)
# M1: the section id "preamble" is reserved: it would share preamble.bbcode and the part name with the real preamble.
nat_test(desc_split_preamble_id EXIT 1 OUT_EMPTY ERR "reserved" ARGS desc-split --file ${TESTS}/fixtures/preamble_section.bbcode)
nat_test(desc_init_preamble_id EXIT 1 ERR "reserved" COPY "${TESTS}/desc_root=>${TEST_WORK}/preamble_root"
         ARGS desc-init 7 --root ${TEST_WORK}/preamble_root --from-file ${TESTS}/fixtures/preamble_section.bbcode
         FILE_ABSENT ${TEST_WORK}/preamble_root/skyrimspecialedition/7/page.json)
nat_test(desc_build_preamble_id EXIT 1 ERR "reserved" COPY "${TESTS}/desc_root=>${TEST_WORK}/preamble_root2"
         PRE desc-new 8 --root ${TEST_WORK}/preamble_root2 --template preambleid --offline --force
         ARGS desc-build 8 --root ${TEST_WORK}/preamble_root2)

# M9/B3: in --list, a bad line (a header, a non-numeric id, too many values) fails only that line; the run goes on.
# A quoted CSV value ("266") reads as 266; # lines are comments.
nat_test(list_bad_line_continues EXIT 1 REPLAY ${TESTS}/replay/desc.json ARGS desc --list ${TESTS}/fixtures/list_with_bad_lines.txt --interval 0
         OUT "\"line\":2,[^\n]*\"ok\":false[^\n]*mod id must be a number.*\"line\":3,[^\n]*\"ok\":true[^\n]*Replayed Mod.*\"line\":4,[^\n]*\"ok\":false.*\"line\":5,[^\n]*\"ok\":false"
         ERR "3 of 4 items failed")

# mods: many mods at once through GraphQL, 50 per request, each request with count set (the API's default page is 20
# and drops the rest silently). 55 ids are 2 requests (count 50, then 5); ids GraphQL doesn't return are not_found.
set(FIX ${TESTS}/fixtures)
set(GQL_LOG replay-requests.jsonl)
nat_test(mods_chunks REPLAY ${TESTS}/replay/mods_batch.json
         ARGS mods 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,52,53,54,55 --interval 0
         OUT "\"requested\": 55,[^{]*\"returned\": 53,[^{]*\"not_found\": \\[[ \r\n]*7,[ \r\n]*55[ \r\n]*\\].*\"mod_id\": 1,.*\"uploader\": \"uploader1\",.*\"mod_id\": 3,[^}]*\"status\": \"hidden\".*\"mod_id\": 4,[^}]*\"adult\": true.*\"mod_id\": 54,"
         FILE_MATCH "${TEST_DATA}/mods_chunks/${GQL_LOG}=>legacyModsByDomain[^\n]*count..:50[}][^\n]*\n[^\n]*legacyModsByDomain[^\n]*count..:5[}]"
                    "${TEST_DATA}/mods_chunks/nexus-api-tool-usage.jsonl=>\"command\":\"mods\",\"api\":\"graphql\"")
nat_test(mods_not_found REPLAY ${TESTS}/replay/mods_small.json ARGS mods 266 12604 --interval 0
         OUT "\"not_found\": \\[[ \r\n]*12604[ \r\n]*\\].*\"summary\": \"A comprehensive bugfixing mod & more.\"")
nat_test(mods_list_file EXIT 1 REPLAY ${TESTS}/replay/mods_small.json ARGS mods --list ${FIX}/mods_list.txt --interval 0
         OUT "\"requested\": 2,.*\"not_found\": \\[[ \r\n]*12604[ \r\n]*\\],[ \r\n]*\"invalid\": .[^}]*\"line\": 1,[^}]*\"value\": \"mod_id\".*\"mod_id\": 266"
         ERR "1 values in .*mods_list.txt aren't mod ids")
nat_test(mods_truncated_batch EXIT 1 OUT_EMPTY ERR "GraphQL returned 2 of 3 mods" REPLAY ${TESTS}/replay/mods_truncated.json ARGS mods 1,2,3 --interval 0)
nat_test(mods_needs_ids EXIT 2 OUT_EMPTY ERR "mods needs mod ids" ARGS mods)
nat_test(mods_bad_id EXIT 2 OUT_EMPTY ERR "\"abc\" isn't a mod id" ARGS mods 12,abc
         FILE_ABSENT ${TEST_DATA}/mods_bad_id/${GQL_LOG})

# check-updates: which source mods have a file newer than the patch's newest file (or a named patch file), with the
# newer files' changelogs. Exit code 4 when any is newer, 0 when none is, 1 when a pair can't be checked.
set(CU_REPLAY ${TESTS}/replay/check_updates.json)
nat_test(check_updates_newer EXIT 4 REPLAY ${CU_REPLAY} ARGS check-updates --pairs ${FIX}/pairs_mixed.txt --interval 0
         OUT "\"checked\": 3,[ \r\n]*\"newer\": 2,[ \r\n]*\"failed\": 0,[ \r\n]*\"updates_found\": true.*\"source_mod_id\": 100,.*\"patch_file_id\": 9001,.*\"newer\": true.*\"file_id\": 1002,.*\"Fixed X\",[ \r\n]*\"Added Y\".*\"source_mod_id\": 200,[^}]*\"newer\": false,.*\"source_mod_id\": 300,.*\"patch_file_id\": 5001,.*\"newer\": true.*\"Big update\""
         NOT_OUT "9002|5002")
nat_test(check_updates_not_newer REPLAY ${CU_REPLAY} ARGS check-updates --pairs ${FIX}/pairs_not_newer.txt --interval 0
         OUT "\"updates_found\": false.*\"newer\": false,.*\"newer_files\": \\[\\]")
nat_test(check_updates_no_changelog EXIT 4 REPLAY ${CU_REPLAY} ARGS check-updates --pairs ${FIX}/pairs_no_changelog.txt --interval 0
         OUT "\"file_id\": 1003,[^}]*\"changelog\": null[ \r\n]*}[ \r\n]*\\],[ \r\n]*\"changelog_missing\": true")
nat_test(check_updates_from_reqs EXIT 4 REPLAY ${CU_REPLAY} ARGS check-updates 900 --interval 0
         OUT "\"checked\": 2,.*\"sources_from_requirements_of\": 900,.*\"mod_id\": 55,[^}]*a mod of another game.*\"reason\": \"an external requirement.*\"source_mod_id\": 100,.*\"source_mod_id\": 200,"
         FILE_MATCH "${TEST_DATA}/check_updates_from_reqs/${GQL_LOG}=>nexusRequirements")
nat_test(check_updates_not_found EXIT 1 REPLAY ${CU_REPLAY} ARGS check-updates --pairs ${FIX}/pairs_not_found.txt --interval 0
         OUT "\"failed\": 1,.*\"source_mod_id\": 777,[^}]*\"ok\": false,[^}]*not_found.*\"source_mod_id\": 200,[^}]*\"ok\": true"
         ERR "1 of 2 pairs could not be checked")
nat_test(check_updates_needs_input EXIT 2 OUT_EMPTY ERR "needs a patch mod" ARGS check-updates)
nat_test(check_updates_not_both EXIT 2 OUT_EMPTY ERR "not both" ARGS check-updates 900 --pairs ${FIX}/pairs_mixed.txt)
nat_test(check_updates_bad_patch EXIT 2 OUT_EMPTY ERR "<mod>:<file>" ARGS check-updates 900:abc)
nat_test(check_updates_bad_line EXIT 2 OUT_EMPTY ERR "pairs_bad_line.txt line 2: expected" REPLAY ${CU_REPLAY}
         ARGS check-updates --pairs ${FIX}/pairs_bad_line.txt FILE_ABSENT ${TEST_DATA}/check_updates_bad_line/${GQL_LOG})
nat_test(help_new_commands OUT "mods <mod>.*check-updates --pairs.*4 check-updates" ARGS --help)
nat_test(check_updates_not_listable EXIT 2 ERR "doesn't run from --list" ARGS check-updates --list ${FIX}/pairs_mixed.txt)
# search-files (in both copies since 2026-12-01): the argument checks (no network)
nat_test(search_needs_filter EXIT 2 ERR "search-files needs --ext or --name" ARGS search-files)
nat_test(search_bad_range EXIT 2 ERR "--mod-range must look like 1000-2000" ARGS search-files --ext esp --mod-range 5)
nat_test(search_max_results EXIT 2 ERR "--max-results must be 1 to 10,000" ARGS search-files --ext esp --max-results 10001)
nat_test(search_help_default OUT "1,000 results by default" ARGS --help)
# updated-since: the argument checks (no network)
nat_test(updated_since_help OUT "updated-since <date>" ARGS --help)
nat_test(updated_since_needs_date EXIT 2 ERR "takes one date" ARGS updated-since)
nat_test(updated_since_bad_date EXIT 2 ERR "must be a date" ARGS updated-since nope)
nat_test(updated_since_bad_month EXIT 2 ERR "isn't a valid date" ARGS updated-since 2026-13-01)
nat_test(updated_since_until_order EXIT 2 ERR "--until must be later" ARGS updated-since 2026-10-11 --until 2026-10-01)
nat_test(updated_since_max_results EXIT 2 ERR "--max-results must be 1 to 1,000,000" ARGS updated-since 2026-10-11 --max-results 0)
nat_test(updated_since_not_listable EXIT 2 ERR "doesn't run from --list" ARGS updated-since --list ${FIX}/pairs_mixed.txt)

# B1/M14: once the usage log passes 8 MB it is pruned (under the lock) to at most 4 MB, so it isn't rewritten on every
# request when 8 days of entries are over 8 MB. The newest entry is kept.
add_test(NAME usage_prune_setup COMMAND ${CMAKE_COMMAND} -DOUT_DIR=${TEST_DATA}/usage_prune -P ${TESTS}/make_big_log.cmake)
set_tests_properties(usage_prune_setup PROPERTIES FIXTURES_SETUP big_log)
nat_test(usage_prune KEEP_DATA OUT "Replayed Mod" REPLAY ${TESTS}/replay/desc.json ARGS desc 266 --interval 0
         FILE_SMALLER "${TEST_DATA}/usage_prune/nexus-api-tool-usage.jsonl=>4200000"
         FILE_MATCH "${TEST_DATA}/usage_prune/nexus-api-tool-usage.jsonl=>\"command\":\"desc\"")
set_tests_properties(usage_prune PROPERTIES FIXTURES_REQUIRED big_log)
