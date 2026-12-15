# 职责：声明公共库的源文件、依赖方向，并在构建时选择性接入 Web 管理适配器。
# 产品依赖 embfw_app；应用依赖运行时和配置，运行时不反向依赖产品、数据库或 TLS。
function(embfw_module name)
  add_library(${name} STATIC ${ARGN})
  target_include_directories(${name} PUBLIC "${PROJECT_SOURCE_DIR}")
  target_link_libraries(${name} PUBLIC lsx::static Threads::Threads)
endfunction()
# 显式列出翻译单元，防止临时文件或板厂示例被自动编入设备程序。
embfw_module(embfw_runtime
  runtime/contract.cpp
  runtime/runtime.cpp
  runtime/sample_batch.cpp
  adapters/lsx/scheduler.cpp
  adapters/linux/status.cpp
  services/log.cpp)

embfw_module(embfw_config adapters/sqlite/config.cpp)
target_link_libraries(embfw_config PRIVATE embfw_sqlite)

embfw_module(embfw_app
  app/main.cpp
  app/application.cpp
  app/maintenance.cpp
  app/report.cpp
  app/session.cpp)
target_link_libraries(embfw_app PUBLIC embfw_runtime embfw_config)
target_compile_definitions(embfw_app PRIVATE EMBFW_VERSION="${PROJECT_VERSION}")
if(EMBFW_WEB)
  if(CMAKE_CROSSCOMPILING AND (NOT CMAKE_FIND_ROOT_PATH_MODE_LIBRARY STREQUAL "ONLY"
      OR NOT CMAKE_FIND_ROOT_PATH_MODE_INCLUDE STREQUAL "ONLY"))
    message(FATAL_ERROR "TLS requires a toolchain that resolves only target headers/libraries")
  endif()
  find_package(OpenSSL 3.0 REQUIRED COMPONENTS SSL Crypto)
  embfw_module(embfw_http
    web/transport/server.cpp
    web/transport/api.cpp
    web/transport/access.cpp
    web/transport/query.cpp
    web/transport/configuration.cpp)
  target_link_libraries(embfw_http PUBLIC embfw_runtime embfw_config OpenSSL::SSL OpenSSL::Crypto)
  target_include_directories(embfw_http PRIVATE "${PROJECT_BINARY_DIR}/generated")
  target_compile_definitions(embfw_app PRIVATE EMBFW_WEB=1)
  target_link_libraries(embfw_app PUBLIC embfw_http)
  # 静态页面与入口是一组：重新配置时把精确摘要写入生成头，服务启动时校验。
  foreach(asset index.html app.js style.css)
    set(path "${PROJECT_SOURCE_DIR}/web/ui/${asset}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
    string(REPLACE "." "_" symbol "${asset}")
    file(SHA256 "${path}" "${symbol}")
    install(FILES "${path}" DESTINATION "${CMAKE_INSTALL_DATADIR}/embfw/ui")
  endforeach()
  configure_file(cmake/asset_hashes.hpp.in generated/embfw_asset_hashes.hpp @ONLY)
endif()
