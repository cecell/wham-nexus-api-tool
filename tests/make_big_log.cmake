# Writes a usage log of about 9 MB of recent entries into OUT_DIR, for the log-prune test.
#   cmake -DOUT_DIR=<folder> -P make_big_log.cmake
string(TIMESTAMP now "%s" UTC)
set(line "{\"t\":${now}000,\"command\":\"filler\",\"api\":\"graphql\",\"kind\":\"query\",\"method\":\"POST\",\"url\":\"https://api.nexusmods.com/v2/graphql\",\"status\":200}\n")
set(block "${line}")
foreach(i RANGE 1 10)  # 2^10 lines of ~150 bytes = ~150 KB
    string(APPEND block "${block}")
endforeach()
set(text "")
foreach(i RANGE 1 60)  # ~9 MB
    string(APPEND text "${block}")
endforeach()
file(REMOVE_RECURSE "${OUT_DIR}")
file(MAKE_DIRECTORY "${OUT_DIR}")
file(WRITE "${OUT_DIR}/nexus-api-tool-usage.jsonl" "${text}")
