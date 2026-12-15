# 职责：在本机构建目录解开固定摘要的依赖；不从公网下载，不混用预编译库。
function(embfw_unpack filename expected_sha256 entry out)
  set(archive "${PROJECT_SOURCE_DIR}/vendor/${filename}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${archive}")
  file(SHA256 "${archive}" actual)
  if(NOT actual STREQUAL expected_sha256)
    message(FATAL_ERROR "Unrecognized or corrupted dependency: ${filename}")
  endif()
  set(base "${PROJECT_BINARY_DIR}/_sources/${actual}")
  file(MAKE_DIRECTORY "${base}")
  file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${base}")
  set("${out}" "${base}/${entry}" PARENT_SCOPE)
endfunction()

find_package(Threads REQUIRED)
embfw_unpack("liblsx-v0.8.5-source.zip"
  "887c4f033aebf9582dd7b0b6ac9344556b6d4f7adba507ac833acc338b3b321e"
  "liblsx-v0.8.5" EMBFW_LSX)
# 仅编入单个静态 liblsx；底层库的例程与自测不随固件交付。
set(TARGET_TYPE static CACHE STRING "liblsx variant" FORCE)
set(ENABLE_TESTS OFF CACHE BOOL "liblsx internal tests" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "liblsx own examples" FORCE)
set(ENABLE_OPENMP OFF CACHE BOOL "liblsx OpenMP" FORCE)
set(COMPILER_TARGET "${CMAKE_SYSTEM_PROCESSOR}" CACHE STRING "liblsx output label" FORCE)
add_subdirectory("${EMBFW_LSX}" _build/lsx EXCLUDE_FROM_ALL)

option(EMBFW_SYSTEM_SQLITE "Use target sysroot matching sqlite3 dev package" OFF)
if(EMBFW_SYSTEM_SQLITE)
  # 外部 SQLite 必须来自目标 sysroot，不能误链接开发机库。
  if(CMAKE_CROSSCOMPILING AND NOT (CMAKE_FIND_ROOT_PATH_MODE_LIBRARY STREQUAL "ONLY"
     AND CMAKE_FIND_ROOT_PATH_MODE_INCLUDE STREQUAL "ONLY"))
    message(FATAL_ERROR "Cross build requires target-only include/library lookup")
  endif()
  find_package(SQLite3 3.35 REQUIRED)
  add_library(embfw_sqlite INTERFACE)
  target_link_libraries(embfw_sqlite INTERFACE SQLite::SQLite3)
else()
  embfw_unpack("sqlite-amalgamation-3480000.zip"
    "d9a15a42db7c78f88fe3d3c5945acce2f4bfe9e4da9f685cd19f6ea1d40aa884"
    "sqlite-amalgamation-3480000" EMBFW_SQLITE)
  add_library(embfw_sqlite STATIC "${EMBFW_SQLITE}/sqlite3.c")
  target_include_directories(embfw_sqlite PUBLIC "${EMBFW_SQLITE}")
  target_compile_definitions(embfw_sqlite PRIVATE SQLITE_THREADSAFE=1 SQLITE_OMIT_LOAD_EXTENSION
     SQLITE_DEFAULT_MEMSTATUS=0 SQLITE_DQS=0 SQLITE_DEFAULT_WAL_SYNCHRONOUS=2)
  target_link_libraries(embfw_sqlite PUBLIC Threads::Threads)
  if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(embfw_sqlite PRIVATE -fvisibility=hidden)
  endif()
endif()
