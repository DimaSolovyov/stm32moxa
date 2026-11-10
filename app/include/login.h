/*
 * login: пароль на всех shell-консолях (UART + telnet) и, позже, вебе.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef MOXA_LOGIN_H_
#define MOXA_LOGIN_H_

#ifdef __cplusplus
extern "C" {
#endif

/* Проверка пароля. 0 — верно, иначе -EINVAL. */
int moxa_auth_check(const char *pass);

/* Смена пароля (old -> new) с записью во flash (moxa/auth).
 * 0 — ок, -EACCES — старый пароль неверен, -EINVAL — новый пустой
 * или длиннее 32, иначе — ошибка записи в settings.
 */
int moxa_auth_set(const char *old_pass, const char *new_pass);

#ifdef __cplusplus
}
#endif

#endif /* MOXA_LOGIN_H_ */
