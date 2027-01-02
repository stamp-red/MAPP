# With a shared runtime directory the CLI is already its own sibling.
get_filename_component(cli_name "${cli}" NAME)
file(REAL_PATH "${cli}" source)
file(REAL_PATH "${sibling_dir}/${cli_name}" destination)
if(NOT source STREQUAL destination)
    file(MAKE_DIRECTORY "${sibling_dir}")
    file(COPY_FILE "${cli}" "${sibling_dir}/${cli_name}" ONLY_IF_DIFFERENT)
endif()
