/*
 * web monitor (W4): 2 КБ кольцо в DTCM (ws.c). bridge.c «отводит» в него
 * байты линии (web_mon_tap), поток web_ws (ws.c) дренирует и шлёт по /ws.
 *
 * Запись в кольце: [u8 n (1-based)][u8 dir 0=RX 1=TX][u32 ms LE][u16 dlen LE][data...]
 * Кадр на WS тот же без dlen: [u8 n][u8 dir][u32 ms LE][data...]
 *
 * Переполнение: кадр теряется, растёт mon_dropped, мост не ждёт.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef MOXA_MON_H_
#define MOXA_MON_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Заголовок записи кольца: n + dir + ms + dlen. */
#define MON_REC_LEN 8
/* Макс. длина данных одной записи (CHUNK моста). */
#define MON_DATA_MAX 512

/* Подписать порт (idx 0-based), -1 — отписаться. Кольцо сбрасывается. */
void web_mon_set(int idx);

/*
 * Отвести байты линии в кольцо (вызывается из потоков моста). Неблокируемо:
 * нет места — кадр теряется, mon_dropped растёт.
 */
void web_mon_tap(int idx, bool tx, const uint8_t *data, size_t len);

/* Прочитать одну запись в buf (не меньше MON_REC_LEN + MON_DATA_MAX):
 * полную длину, 0 — в кольце пусто. */
int web_mon_read(uint8_t *buf, size_t len);

/* Байты, потерянные из-за переполнения, с последней подписки. */
uint32_t web_mon_dropped(void);

#endif /* MOXA_MON_H_ */
