<script setup>
import { computed, ref } from 'vue'
import { board, hist, rates, HIST } from '../composables/useBoard.js'
import { fmtShort } from '../format.js'

// Свой SVG вместо библиотеки графиков: две линии за 60 с.
const W = 1000
const H = 190
const which = ref('all')

const series = computed(() => {
  if (which.value !== 'all') return hist.value[which.value] || { rx: [], tx: [] }
  const rx = Array(HIST).fill(0)
  const tx = Array(HIST).fill(0)
  for (const h of hist.value) h.rx.forEach((v, k) => { rx[k] += v; tx[k] += h.tx[k] })
  return { rx, tx }
})
const max = computed(() => Math.max(100, ...series.value.rx, ...series.value.tx) * 1.15)
const path = (a) => a.map((y, k) => `${k ? 'L' : 'M'}${((k / (HIST - 1)) * W).toFixed(1)},${(H - (y / max.value) * H).toFixed(1)}`).join('')
const now = (key) => series.value[key][HIST - 1] ?? 0
const clients = computed(() => board.ports.filter((p) => p.client).length)
</script>

<template>
  <section class="card bg-base-100 shadow-sm">
    <div class="card-body p-4">
      <h2 class="card-title text-sm uppercase tracking-wide opacity-70">
        Трафик
        <span class="ml-auto flex gap-3 text-xs normal-case font-normal">
          <span class="flex items-center gap-1"><i class="inline-block w-3 h-0.5 bg-rx"></i>RX</span>
          <span class="flex items-center gap-1"><i class="inline-block w-3 h-0.5 bg-tx"></i>TX</span>
          <select v-model="which" class="select select-xs w-auto">
            <option value="all">Все порты</option>
            <option v-for="(p, i) in board.ports" :key="p.n" :value="i">{{ p.n }} · {{ p.uart.toUpperCase() }}</option>
          </select>
        </span>
      </h2>
      <div class="stats stats-vertical sm:stats-horizontal border border-base-300 w-full">
        <div class="stat py-2"><div class="stat-title text-xs">RX сейчас</div><div class="stat-value text-lg font-mono">{{ fmtShort(now('rx')) }}Б/с</div></div>
        <div class="stat py-2"><div class="stat-title text-xs">TX сейчас</div><div class="stat-value text-lg font-mono">{{ fmtShort(now('tx')) }}Б/с</div></div>
        <div class="stat py-2"><div class="stat-title text-xs">Клиентов</div><div class="stat-value text-lg font-mono">{{ clients }} / {{ board.ports.length }}</div></div>
      </div>
      <svg class="block w-full h-48 mt-2" :viewBox="`0 0 ${W} ${H}`" preserveAspectRatio="none">
        <line v-for="f in [0.25, 0.5, 0.75]" :key="f" x1="0" :x2="W" :y1="H * f" :y2="H * f" class="stroke-base-300" stroke-dasharray="4 4" />
        <path :d="`${path(series.rx)}L${W},${H}L0,${H}Z`" class="fill-rx opacity-15" />
        <path :d="path(series.rx)" class="stroke-rx fill-none" stroke-width="2" vector-effect="non-scaling-stroke" />
        <path :d="path(series.tx)" class="stroke-tx fill-none" stroke-width="2" vector-effect="non-scaling-stroke" />
      </svg>
      <div class="flex justify-between text-xs opacity-60"><span>−60 с</span><span>макс. шкалы {{ fmtShort(max) }}Б/с</span><span>сейчас</span></div>
    </div>
  </section>
</template>
