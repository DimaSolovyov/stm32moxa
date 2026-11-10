/*
 * W1: iterable-секция HTTP-ресурсов сервиса moxa_http.
 * HTTP_RESOURCE_DEFINE(...) кладёт дескрипторы в секцию
 * http_resource_desc_moxa_http, HTTP_SERVICE_DEFINE читает диапазон.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <zephyr/linker/iterable_sections.h>

ITERABLE_SECTION_ROM(http_resource_desc_moxa_http, Z_LINK_ITERABLE_SUBALIGN)
