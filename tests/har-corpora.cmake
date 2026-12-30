cmake_minimum_required(VERSION 3.25)

# Pin the entire byte stream, including row order, omitted fields and marker positions.
function(check name expected_size expected_digest)
    set(file "${name}.har")
    execute_process(COMMAND "${GENERATOR}" "${name}" "${file}" COMMAND_ERROR_IS_FATAL ANY)
    file(SIZE "${file}" size)
    file(SHA256 "${file}" digest)
    if(NOT size EQUAL expected_size OR NOT digest STREQUAL expected_digest)
        message(FATAL_ERROR "${name} v1 changed, got ${size} bytes and SHA256 ${digest}")
    endif()
endfunction()

check(accounting 47792 285e9faa4dad37da6e903292f69ca46e4e50a64389f15f43ee27c4c6fcd2f13f)
check(everyday 4786045 ee3f046cf78d555598cfc442fc46915a19c78b0f4ad7309a9d20eb614d305fd5)
check(large 104800089 bfe3f5892d121048e3c261a9ed3fc650c607e13a8a2439b62d7df1ae8858feff)
