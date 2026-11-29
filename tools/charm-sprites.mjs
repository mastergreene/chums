// Renders Garfield's poses for the 1.85B (app/ChumsCharm) as PNGs with alpha, from the same shapes as the Android
// rig (app/ChumsAndroid/.../character/GarfieldRig.kt): the sheet's 200-unit grid, drawn at SIZE px. The firmware
// embeds the PNGs and decodes them once (LVGL's lodepng); the rims, the hop and the breathing are drawn live there.
//   node tools/charm-sprites.mjs        (needs Playwright: npm i -g playwright && npx playwright install chromium)
import fs from 'node:fs'
import path from 'node:path'
import { createRequire } from 'node:module'

const SIZE = 192                                   // the Muse home's character: 50-55 % of the 360 px screen
const OUT = path.join(import.meta.dirname, '../app/ChumsCharm/main/sprites')

const C = { fur: '#F5902F', stripe: '#B9580F', cream: '#FFF4E4', pupil: '#120B07', nose: '#FF8DA6', mouth: '#5E2B0B', porch: '#3DB2FF', void: '#000000' }

// ----- the sheet's shapes (GarfieldRig.kt) -----
const BODY = 'M60,178 L140,178 Q152,178 151,164 L146,128 Q142,104 100,104 Q58,104 54,128 L49,164 Q48,178 60,178 Z'
const BODY_STRIPES = 'M55,134 Q63,135 66,141 M53,150 Q61,151 64,157 M145,134 Q137,135 134,141 M147,150 Q139,151 136,157'
const BIB = 'M100,112 Q120,120 116,146 Q110,168 100,170 Q90,168 84,146 Q80,120 100,112 Z'
const HEAD = 'M100,38 C134,38 152,56 152,80 C152,104 130,118 100,118 C70,118 48,104 48,80 C48,56 66,38 100,38 Z'
const FACE_MARKS = 'M86,56 L90,46 L100,54 L110,46 L114,56 M49,76 L59,78 M49,86 L59,86 M151,76 L141,78 M151,86 L141,86'
const WHISKERS = 'M62,99 L36,95 M62,104 L36,108 M138,99 L164,95 M138,104 L164,108'
const NOSE = 'M95.5,96 L104.5,96 L100,101.5 Z'
const MOUTH_W = 'M100,101.5 L100,104.5 M93.5,104 Q96.5,108 100,104.5 Q103.5,108 106.5,104'
const MOUTH_FLAT = 'M95,105 Q100,103 105,105'
const MOUTH_OPEN = 'M93,103 Q100,116 107,103 Z'
const HAPPY_EYES = 'M68,84 Q80,68 92,84 M108,84 Q120,68 132,84'
const EAR_L = 'M52,66 L58,26 Q60,16 68,22 L92,42 Z', EAR_L_IN = 'M60,56 L63,32 Q64,27 68,30 L82,43 Z'
const EAR_R = 'M148,66 L142,26 Q140,16 132,22 L108,42 Z', EAR_R_IN = 'M140,56 L137,32 Q136,27 132,30 L118,43 Z'
const EAR_L_UP = 'M52,64 L56,18 Q58,8 66,14 L92,42 Z', EAR_L_UP_IN = 'M60,54 L62,28 Q63,21 67,24 L82,43 Z'
const EAR_R_UP = 'M148,64 L144,18 Q142,8 134,14 L108,42 Z', EAR_R_UP_IN = 'M140,54 L138,28 Q137,21 133,24 L118,43 Z'
const TAIL = 'M140,170 C172,170 180,140 168,116', TAIL_TIP = 'M172,127 Q171,121 168,116'
const TAIL_HOOK = 'M142,170 C162,170 168,150 168,118 C168,100 172,92 180,92', TAIL_HOOK_TIP = 'M169,104 C169,97 173,92 180,92'
const TAIL_UP = 'M142,170 C162,170 168,150 168,120 L168,92', TAIL_UP_TIP = 'M168,104 L168,92'
const HOUSE = 'M90,27 L100,18 L110,27 L110,36 L90,36 Z', HOUSE_DOOR = 'M97.5,36 L97.5,30 L102.5,30 L102.5,36'
const BUBBLE_TAIL = 'M152,53 L149,63 L160,55 Z'
const B_TAIL = 'M142,172 C162,176 176,176 184,168'
const B_BIB = 'M100,118 Q120,124 116,146 Q110,168 100,170 Q90,168 84,146 Q80,124 100,118'
const B_EARS = 'M52,72 L30,46 Q24,38 34,38 L88,44 M148,72 L170,46 Q176,38 166,38 L112,44'
const B_WHISKERS = 'M66,99 L42,96 M66,104 L42,107 M134,99 L158,96 M134,104 L158,107'
const B_NOSE = 'M96.5,97 L103.5,97 L100,101 Z', B_MOUTH = 'M95,106 L105,106'

const EYES = {
  idle: { white: 13, pupil: 8.5, px: 81.5, py: 81.5, rpx: 121.5, glint: 3.2, gx: 77, gy: 76, small: 1.4, sdx: 8, sdy: 9.5 },
  listening: { white: 15.5, pupil: 11, px: 80.5, py: 81, rpx: 120.5, glint: 3.8, gx: 75, gy: 75, small: 1.6, sdx: 10.5, sdy: 11 },
  thinking: { white: 13, pupil: 8, px: 85, py: 75, rpx: 125, glint: 2.6, gx: 82, gy: 72, small: 0, sdx: 8, sdy: 9.5 },
  alert: { white: 14, pupil: 6, px: 82, py: 75, rpx: 118, glint: 2, gx: 80, gy: 73, small: 0, sdx: 8, sdy: 9.5 },
}

const fill = (d, c) => `<path d="${d}" fill="${c}"/>`
const line = (d, c, w, extra = '') => `<path d="${d}" fill="none" stroke="${c}" stroke-width="${w}" stroke-linecap="round" stroke-linejoin="round" ${extra}/>`
const dot = (x, y, r, c) => `<circle cx="${x}" cy="${y}" r="${r}" fill="${c}"/>`

/// The cat in one pose. o: { ears: 'rest'|'up'|'rightUp', tail: 'rest'|'hook'|'up', eyes: key of EYES|'happy', lids, mouth }
function cat(o) {
  const [tail, tip] = o.tail === 'hook' ? [TAIL_HOOK, TAIL_HOOK_TIP] : o.tail === 'up' ? [TAIL_UP, TAIL_UP_TIP] : [TAIL, TAIL_TIP]
  const up = o.ears === 'up'
  const [l, li] = up ? [EAR_L_UP, EAR_L_UP_IN] : [EAR_L, EAR_L_IN]
  const [r, ri] = up || o.ears === 'rightUp' ? [EAR_R_UP, EAR_R_UP_IN] : [EAR_R, EAR_R_IN]
  let s = ''
  s += line(tail, C.fur, 14)
  s += `<path d="${tail}" fill="none" stroke="${C.stripe}" stroke-width="14" stroke-dasharray="0 16 5 8 5 8 5 8 5 200"/>`
  s += line(tip, C.cream, 14)
  s += fill(BODY, C.fur) + line(BODY_STRIPES, C.stripe, 4) + fill(BIB, C.cream)
  for (const [ear, inner] of [[l, li], [r, ri]]) s += fill(ear, C.fur) + line(ear, C.fur, 4) + fill(inner, C.stripe)
  s += fill(HEAD, C.fur) + line(FACE_MARKS, C.stripe, 4)
  if (o.eyes === 'happy') s += line(HAPPY_EYES, C.pupil, 5)
  else {
    const e = EYES[o.eyes], lids = Math.max(o.lids ?? 1, 0.08)
    let eyes = ''
    for (const [cx, px, gx] of [[80, e.px, e.gx], [120, e.rpx, e.gx + (o.eyes === 'alert' ? 36 : 40)]]) {
      eyes += dot(cx, 80, e.white, C.cream) + dot(px, e.py, e.pupil, C.pupil) + dot(gx, e.gy, e.glint, C.cream)
      if (e.small > 0) eyes += dot(gx + e.sdx, e.gy + e.sdy, e.small, C.cream)
    }
    s += `<g transform="translate(0 80) scale(1 ${lids}) translate(0 -80)">${eyes}</g>`
  }
  s += line(WHISKERS, C.cream, 2) + fill(NOSE, C.nose) + line(NOSE, C.nose, 2.5)
  if (o.mouth === 'open') s += fill(MOUTH_OPEN, C.mouth) + line(MOUTH_OPEN, C.mouth, 2)
  else if (o.mouth === 'flat') s += line(MOUTH_FLAT, C.mouth, 2.2)
  else if (o.mouth === 'o') s += dot(100, 106, 2.6, C.mouth)
  else s += line(MOUTH_W, C.mouth, 2.2)
  if (o.house) s += line(HOUSE, C.porch, 3) + line(HOUSE_DOOR, C.porch, 2.4)
  return s
}

/// Basic mode (the hub is out of reach): the outline at full strength; the firmware dims it and makes it breathe.
function basic() {
  return line(B_TAIL, C.fur, 3) + line(BODY, C.fur, 3) + `<path d="${B_BIB}" fill="none" stroke="${C.cream}" stroke-width="2.5"/>` +
    line(B_EARS, C.fur, 3) + fill(HEAD, C.void) + `<path d="${HEAD}" fill="none" stroke="${C.fur}" stroke-width="3"/>` +
    [80, 120].map(cx => `<circle cx="${cx}" cy="80" r="11" fill="none" stroke="${C.cream}" stroke-width="2.5"/>` + dot(cx, 81, 4, C.cream)).join('') +
    line(B_WHISKERS, C.cream, 1.6) + fill(B_NOSE, C.nose) + line(B_MOUTH, C.fur, 2) + dot(100, 22, 9, C.cream) + dot(104.5, 18, 7.5, C.void)
}

/// The message bubble, alone: it pops over the message poses and goes after 2 s.
const bubble = () => `<rect x="148" y="36" width="27" height="20" rx="8" fill="${C.cream}"/>` + fill(BUBBLE_TAIL, C.cream) +
  [155, 161.5, 168].map(x => dot(x, 46, 2, C.pupil)).join('')

const POSES = {
  idle: cat({ ears: 'rest', tail: 'rest', eyes: 'idle' }),
  blink: cat({ ears: 'rest', tail: 'rest', eyes: 'idle', lids: 0.08 }),
  listening: cat({ ears: 'up', tail: 'rest', eyes: 'listening' }),
  thinking: cat({ ears: 'rightUp', tail: 'rest', eyes: 'thinking', mouth: 'flat' }),
  talk_open: cat({ ears: 'up', tail: 'hook', eyes: 'happy', mouth: 'open' }),
  talk_shut: cat({ ears: 'up', tail: 'hook', eyes: 'happy' }),
  alert: cat({ ears: 'up', tail: 'up', eyes: 'alert', mouth: 'o' }),
  approval: cat({ ears: 'up', tail: 'up', eyes: 'alert', mouth: 'o', house: true }),
  basic: basic(),
  bubble: bubble(),
}

const { chromium } = createRequire(import.meta.url)('playwright')
const browser = await chromium.launch()
const page = await browser.newPage({ viewport: { width: SIZE, height: SIZE }, deviceScaleFactor: 1 })
fs.mkdirSync(OUT, { recursive: true })
for (const [name, body] of Object.entries(POSES)) {
  await page.setContent(`<html><body style="margin:0;background:transparent"><svg xmlns="http://www.w3.org/2000/svg" width="${SIZE}" height="${SIZE}" viewBox="0 0 200 200">${body}</svg></body></html>`)
  await page.screenshot({ path: path.join(OUT, `${name}.png`), omitBackground: true, clip: { x: 0, y: 0, width: SIZE, height: SIZE } })
  console.log('wrote', path.relative(process.cwd(), path.join(OUT, `${name}.png`)))
}
await browser.close()
