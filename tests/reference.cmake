cmake_minimum_required(VERSION 3.25)
set(fixtures "${CMAKE_CURRENT_LIST_DIR}/../fixtures/lines-v1")

function(check left right alignments forced possible)
    execute_process(COMMAND "${REFERENCE}" "${fixtures}/${left}.txt" "${fixtures}/${right}.txt"
        OUTPUT_VARIABLE actual COMMAND_ERROR_IS_FATAL ANY)
    set(expected "${alignments}\nforced ${forced}\npossible ${possible}\n")
    if(NOT actual STREQUAL expected)
        message(FATAL_ERROR "${left} / ${right} expected\n${expected}got\n${actual}")
    endif()
endfunction()

check(before after "[(1,1),(3,2)]|[(2,1),(3,2)]" "[(3,2)]" "[(1,1),(2,1),(3,2)]")
check(empty empty "[]" "[]" "[]")
check(standard express "[]" "[]" "[]")
check(after reverse "[(1,2)]|[(2,1)]" "[]" "[(1,2),(2,1)]")
check(before before "[(1,1),(2,2),(3,3)]" "[(1,1),(2,2),(3,3)]" "[(1,1),(2,2),(3,3)]")
check(duplicate express "[(1,1)]|[(2,1)]" "[]" "[(1,1),(2,1)]")

function(reject path)
    execute_process(COMMAND "${REFERENCE}" "${path}" "${fixtures}/empty.txt"
        RESULT_VARIABLE status OUTPUT_VARIABLE actual ERROR_VARIABLE reason)
    if(NOT status STREQUAL "1" OR NOT actual STREQUAL "" OR reason STREQUAL "")
        message(FATAL_ERROR "Expected an error and no alignment for ${path}")
    endif()
endfunction()

reject("${fixtures}/absent.txt")
file(WRITE seven.txt "a\na\na\na\na\na\na")
reject(seven.txt)
string(REPEAT "x" 4097 long_line)
file(WRITE long.txt "${long_line}")
reject(long.txt)
