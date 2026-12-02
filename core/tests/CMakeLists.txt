# One line a test: ccf_test(<name> <area>...) builds tests/<name>.cpp against the object libraries of those areas (and
# zstd). Keep the lines sorted.
function(ccf_test name)
  add_executable(${name} ${name}.cpp)
  target_include_directories(${name} PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/include
                             ${CMAKE_SOURCE_DIR}/third_party/zstd/lib)
  target_compile_options(${name} PRIVATE ${CCF_WARN})
  foreach(area ${ARGN})
    target_sources(${name} PRIVATE $<TARGET_OBJECTS:ccf_${area}>)
  endforeach()
  target_sources(${name} PRIVATE $<TARGET_OBJECTS:ccf_zstd>)
  if(CCF_SANITIZE)
    target_compile_options(${name} PRIVATE -fsanitize=${CCF_SANITIZE})
    target_link_options(${name} PRIVATE -fsanitize=${CCF_SANITIZE})
  endif()
  add_test(NAME ${name} COMMAND ${name} WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..)
endfunction()

ccf_test(codec_test codec container schema)
ccf_test(container_test container)
ccf_test(engine_test engine codec container schema)
ccf_test(schema_test schema)
