cmake_minimum_required(VERSION 3.25)
set(archive "${CMAKE_CURRENT_LIST_DIR}/../fixtures/har-v1/bodies.har")
string(RANDOM LENGTH 16 id)
set(db "saved-${id}.db")
set(other "other-${id}.har")
set(options --policy review-v1 --project "${db}")
file(SHA256 "${archive}" before)

function(check code expected)
    execute_process(COMMAND "${MAPP}" ${ARGN} RESULT_VARIABLE actual
        OUTPUT_VARIABLE output ERROR_VARIABLE error)
    set(report "${output}${error}")
    if(NOT actual STREQUAL code OR NOT report MATCHES "${expected}" OR
       report MATCHES "OMIT_|express|T01JVA|private.invalid|${id}|bodies.har")
        message(FATAL_ERROR "Saved CLI result did not match exit ${code} and expected safe output")
    endif()
    set(out "${report}" PARENT_SCOPE)
endfunction()

# Invalid choices cannot create a database. Missing input and output paths stay private.
check(2 "Usage" import "${archive}" ${options} --approve 1 GET label approve --approve 1 GET label omit)
check(2 "Usage" import "${archive}" ${options} --approve 1 GET label unknown)
check(2 "Usage" import "https://private.invalid/" ${options})
check(2 "Usage" import "${archive}" --policy review-v1 --project "${archive}")
file(COPY_FILE "${archive}" "${db}-journal")
check(2 "Usage" import "${db}-journal" ${options})
file(SHA256 "${db}-journal" journal)
if(NOT before STREQUAL journal)
    message(FATAL_ERROR "The archive in the journal location changed")
endif()
file(REMOVE "${db}-journal")
check(4 "archive.read_failure" import "${other}" ${options})
check(4 "storage" compare-saved "${db}" 1 1 1 6)
file(WRITE "${other}" "{")
check(2 "archive.malformed" import "${other}" ${options})
if(EXISTS "${db}")
    message(FATAL_ERROR "Failed import or comparison created a project")
endif()

check(0 "revision 1 [|] admitted 3 [|] skipped 3" import "${archive}" ${options}
    --approve 1 GET delivery approve --approve 3 GET delivery omit --approve 6 GET delivery approve)
if(NOT out MATCHES "ordinal 2 [|] entry.excluded")
    message(FATAL_ERROR "Missing exclusion details")
endif()
check(1 "status agree [|] body different [|] overall different" compare-saved "${db}" 1 1 1 6)
if(NOT out MATCHES "left revision 1 [|] ordinal 1 [|] status 200 [|] body present" OR
   NOT out MATCHES "right revision 1 [|] ordinal 6 [|] status 200 [|] body present")
    message(FATAL_ERROR "Expected original ordinals on both sides")
endif()
check(3 "body removed" compare-saved "${db}" 1 3 1 6)
check(3 "ordinal unavailable" compare-saved "${db}" 1 2 1 6)
check(3 "ordinal unavailable" compare-saved "${db}" 1 1 50 1)
check(2 "Usage" compare-saved "${db}" 1 0 1 6)
check(2 "Usage" compare-saved "${db}" 1 1 1 6x)
check(0 "revision 2 [|] admitted 0 [|] skipped 6" import "${archive}" ${options})
check(3 "ordinal unavailable" compare-saved "${db}" 2 6 1 6)

# Preserve a known status difference when the required body is missing.
file(WRITE "${other}" [=[{"log":{"version":"1.2","entries":[
  {"time":1,"request":{"method":"GET","url":"https://private.invalid/"},"response":{"status":201}},
  {"time":1,"request":{"method":"GET"},"response":{"status":200,"content":{"mimeType":"text/plain","text":"express"}}}
]}}]=])
check(0 "revision 3 [|] admitted 2" import "${other}" ${options}
    --approve 1 GET delivery approve --approve 2 GET delivery approve)
check(3 "status different [|] body incomplete [|] overall incomplete" compare-saved "${db}" 1 6 3 1)
check(0 "status agree [|] body agree [|] overall agree" compare-saved "${db}" 1 6 3 2)
if(NOT out MATCHES "right revision 3 [|] ordinal 2")
    message(FATAL_ERROR "Expected the selected revision")
endif()
file(SHA256 "${archive}" after)
if(NOT before STREQUAL after)
    message(FATAL_ERROR "Source changed")
endif()
file(REMOVE "${db}" "${other}")
