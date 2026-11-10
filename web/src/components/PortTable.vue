<script setup>
import { board, rates } from '../composables/useBoard.js'
import { fmtInt, fmtShort, fmtLine } from '../format.js'

const sel = defineModel({ type: Number })
</script>

<template>
  <section id="ports" class="card bg-base-100 shadow-sm">
    <div class="card-body p-4">
      <h2 class="card-title text-sm uppercase tracking-wide opacity-70">
        Последовательные порты <span class="ml-auto text-xs normal-case font-normal">обновление 1 с</span>
      </h2>
      <div class="overflow-x-auto">
        <table class="table table-sm table-zebra whitespace-nowrap">
          <thead>
            <tr>
              <th>#</th><th>UART</th><th>Формат</th><th>TCP raw / RFC2217</th><th>Клиент</th>
              <th class="text-right">RX, байт</th><th class="text-right">TX, байт</th>
              <th class="text-right">RX, Б/с</th><th class="text-right">TX, Б/с</th><th>Ошибки</th>
            </tr>
          </thead>
          <tbody>
            <tr v-for="(p, i) in board.ports" :key="p.n" class="cursor-pointer hover:bg-base-200"
                :class="{ '!bg-primary/15': p.n === sel }" @click="sel = p.n">
              <td>{{ p.n }}</td>
              <td>{{ p.uart.toUpperCase() }}
                <span class="badge badge-xs badge-outline" :class="p.dma ? 'badge-success' : 'badge-warning'">{{ p.dma ? 'DMA' : 'IRQ' }}</span>
              </td>
              <td class="font-mono">
                <span v-if="p.active" class="tooltip tooltip-left mr-1" :data-tip="`Сохранено: ${p.cfg.baud} ${fmtLine(p.cfg)}`">
                  <span class="badge badge-xs badge-warning">≠</span>
                </span>{{ (p.active ?? p.cfg).baud }} {{ fmtLine(p.active ?? p.cfg) }}
              </td>
              <td class="font-mono">{{ p.raw_port }} / {{ p.rfc_port }}</td>
              <td>
                <template v-if="p.client">
                  <span class="badge badge-xs badge-outline" :class="p.client.mode === 'raw' ? 'badge-info' : 'badge-secondary'">{{ p.client.mode === 'raw' ? 'raw' : 'RFC2217' }}</span>
                  {{ p.client.ip }}
                </template>
                <span v-else class="opacity-40">—</span>
              </td>
              <td class="font-mono text-right">{{ fmtInt(p.stats.rx) }}</td>
              <td class="font-mono text-right">{{ fmtInt(p.stats.tx) }}</td>
              <td class="font-mono text-right">{{ fmtShort(rates[i]?.[0] ?? 0) }}</td>
              <td class="font-mono text-right">{{ fmtShort(rates[i]?.[1] ?? 0) }}</td>
              <td>
                <div v-if="p.errors" class="tooltip tooltip-left" :data-tip="`overrun ${p.stats.overrun}, parity ${p.stats.parity}, framing ${p.stats.framing}`">
                  <span class="badge badge-xs badge-error">{{ p.errors }}</span>
                </div>
                <span v-else class="opacity-40">0</span>
              </td>
            </tr>
          </tbody>
        </table>
      </div>
    </div>
  </section>
</template>
