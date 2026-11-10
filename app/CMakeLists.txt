# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(stm32_moxa)

target_include_directories(app PRIVATE include)
target_sources(app PRIVATE
  src/main.c
  src/uart_port.c
  src/config.c
  src/net_mgr.c
  src/net_cmds.c
  src/shell_cmds.c
  src/bridge.c
  src/rfc2217.c
  src/login.c
)

# W1: веб-интерфейс. Готовая сборка Vue (web/dist/index.html) лежит в git
# и вшивается во flash как gzip; `west build` Node не требует.
# MOXA_WEB_BUILD=ON пересобирает фронт при сборке (нужен npm).
option(MOXA_WEB "Embed web interface (web/dist/index.html)" ON)
option(MOXA_WEB_BUILD "Run `npm run build` during west build" OFF)

if(MOXA_WEB)
  set(WEB_DIR ${CMAKE_CURRENT_LIST_DIR}/../web)
  set(WEB_GEN_DIR ${ZEPHYR_BINARY_DIR}/include/generated/web)

  if(MOXA_WEB_BUILD)
    find_program(NPM npm)
    if(NOT NPM)
      message(FATAL_ERROR "MOXA_WEB_BUILD=ON, но npm не найден")
    endif()
    file(GLOB_RECURSE WEB_SOURCES CONFIGURE_DEPENDS ${WEB_DIR}/src/*)
    add_custom_command(
      OUTPUT ${WEB_DIR}/dist/index.html
      COMMAND ${NPM} --prefix ${WEB_DIR} run build
      DEPENDS ${WEB_SOURCES}
              ${WEB_DIR}/index.html
              ${WEB_DIR}/vite.config.js
              ${WEB_DIR}/package.json
      COMMENT "web: npm run build"
    )
    add_custom_target(moxa_web_build DEPENDS ${WEB_DIR}/dist/index.html)
    add_dependencies(app moxa_web_build)
  endif()

  # dist/index.html -> gzip -> .inc. Нет dist — страница-заглушка.
  file(MAKE_DIRECTORY ${WEB_GEN_DIR})
  if(EXISTS ${WEB_DIR}/dist/index.html)
    generate_inc_file_for_target(app ${WEB_DIR}/dist/index.html
      ${WEB_GEN_DIR}/index.html.gz.inc --gzip)
  else()
    message(WARNING "web/dist/index.html не найден — вшивается заглушка")
    file(WRITE ${WEB_GEN_DIR}/index.html
      "<html><body><h1>web not built</h1>"
      "<p>cd web && npm ci && npm run build</p></body></html>")
    generate_inc_file_for_target(app ${WEB_GEN_DIR}/index.html
      ${WEB_GEN_DIR}/index.html.gz.inc --gzip)
  endif()

  target_sources(app PRIVATE
    src/web/http_srv.c
    src/web/auth.c
    src/web/api_ports.c
    src/web/api_net.c
    src/web/api_sys.c
    src/web/api_config.c
    src/web/ws.c
  )
  zephyr_linker_sources(SECTIONS ${CMAKE_CURRENT_LIST_DIR}/sections-rom.ld)
  zephyr_linker_section_ifdef(CONFIG_HTTP_SERVER
    NAME http_resource_desc_moxa_http
    KVMA RAM_REGION GROUP RODATA_REGION
  )
endif()
