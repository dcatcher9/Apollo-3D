<script setup>
defineProps({ monitor: Boolean })
</script>

<template>
  <svg class="display-art" viewBox="0 0 620 250" aria-hidden="true" focusable="false">
    <defs>
      <linearGradient id="frame" x2="0.12" y2="1">
        <stop stop-color="#96b3c6" />
        <stop offset=".055" stop-color="#33485e" />
        <stop offset=".22" stop-color="#16283d" />
        <stop offset=".55" stop-color="#071223" />
        <stop offset=".96" stop-color="#081325" />
        <stop offset="1" stop-color="#536d85" />
      </linearGradient>
      <linearGradient id="glass" x1=".14" y1="0" x2=".8" y2="1">
        <stop stop-color="#68e4eb" />
        <stop offset=".21" stop-color="#248eaa" />
        <stop offset=".48" stop-color="#145472" />
        <stop offset=".75" stop-color="#102a4c" />
        <stop offset="1" stop-color="#0a172e" />
      </linearGradient>
      <linearGradient id="rim" x2="1" y2=".2">
        <stop stop-color="#9ce3ee" />
        <stop offset=".32" stop-color="#425468" />
        <stop offset=".6" stop-color="#e3faff" />
        <stop offset="1" stop-color="#487482" />
      </linearGradient>
      <linearGradient id="temple" x2="0" y2="1">
        <stop stop-color="#7695aa" />
        <stop offset=".13" stop-color="#273c52" />
        <stop offset=".7" stop-color="#132238" />
        <stop offset="1" stop-color="#040b19" />
      </linearGradient>
      <linearGradient id="dusk" x2=".2" y2="1">
        <stop stop-color="#0d405f" />
        <stop offset=".55" stop-color="#49c7ca" />
        <stop offset=".78" stop-color="#ffce8c" />
        <stop offset="1" stop-color="#e98570" />
      </linearGradient>
      <path id="lens" d="M4 9Q6 1 26 1L108 1Q129 2 128 18L122 51Q117 77 91 80L42 81Q18 80 12 59L2 22Q0 14 4 9Z" />
      <clipPath id="mask"><use href="#lens" /></clipPath>
      <g id="pane">
        <use href="#lens" stroke="#01091b" stroke-width="7" />
        <use href="#lens" fill="url(#glass)" stroke="url(#rim)" stroke-width="1.25" />
        <g clip-path="url(#mask)">
          <path fill="#b4ffff" opacity=".11" d="M65 -5L103 -5 41 90H6ZM109 -5H116L54 90H47Z" />
          <path fill="#020a20" opacity=".36" d="M0 65L36 46 55 51 113 24 149 23V91H0Z" />
          <path fill="none" stroke="#96faff" stroke-width="1.5" opacity=".55" d="M8 17Q6 7 25 7H108" />
          <path fill="none" stroke="#2f91bb" stroke-width="2" opacity=".6" d="M20 60Q24 76 42 76L90 75" />
        </g>
      </g>
    </defs>

    <g fill="none" stroke="#75f6ea" stroke-width=".8">
      <path
        v-for="n in 25"
        :key="n"
        :opacity="0.37 - n * 0.012"
        :d="
          'M-20 ' +
          (205 + n * 3) +
          ' C110 ' +
          (220 - n * 3) +
          ' 158 ' +
          (28 + n * 6) +
          ' 284 ' +
          (112 + n * 5) +
          ' S475 ' +
          (195 + n * 6) +
          ' 660 ' +
          (14 + n * 6)
        "
      />
      <ellipse cx="343" cy="221" rx="170" ry="13" opacity=".34" />
      <ellipse cx="343" cy="221" rx="137" ry="8" opacity=".24" />
    </g>
    <g v-if="monitor" transform="translate(191 13)">
      <path fill="url(#temple)" d="M135 139H174L180 190 236 202 230 208H73L69 203 130 190Z" />
      <rect x="2" y="2" width="307" height="172" rx="10" fill="url(#frame)" stroke="url(#rim)" stroke-width="2" />
      <rect x="11" y="10" width="287" height="150" rx="4" fill="url(#dusk)" />
      <circle cx="198" cy="102" r="33" fill="#ffe2ad" />
      <path fill="#215578" d="M11 98L57 72 110 119 140 93 185 132 242 97 273 121 298 90V160H11Z" />
      <path fill="#142f50" d="M11 80L83 126 105 119 157 146 234 122 254 127 298 109V160H11Z" />
      <path fill="#0d1b34" d="M11 122L73 135 94 149 202 140 218 147 298 126V160H11Z" />
      <rect x="148" y="165" width="13" height="2" rx="1" fill="#75f6ea" />
    </g>
    <g v-else transform="translate(129 39) rotate(-8 216 85)">
      <path
        fill="url(#temple)"
        stroke="#637d91"
        d="M24 33L207 19Q230 19 255 32L321 72Q334 85 321 97L273 76 230 55 27 72Z"
      />
      <path fill="#071426" d="M32 49L211 33Q227 33 242 40L324 87 321 97 216 55 40 75Z" />
      <path
        fill="url(#temple)"
        stroke="url(#rim)"
        d="M277 70L401 5Q420 -5 438 8L462 36Q469 50 452 52L426 37Q419 32 408 43L306 120Z"
      />
      <path fill="#051224" d="M305 101L415 25Q423 19 433 27L460 49 453 53 426 38Q418 34 410 44L301 124Z" />
      <path fill="none" stroke="#8ae8ef" stroke-width="2" d="M324 62L373 35" />
      <path
        fill="url(#frame)"
        stroke="url(#rim)"
        stroke-width="2"
        d="M6 45Q5 28 29 27L117 33Q145 33 164 49Q178 44 201 44L302 53Q325 56 321 77L304 139Q295 169 269 168L200 162Q174 160 164 136L153 102Q146 83 136 102L121 126Q110 144 89 142L55 138Q31 136 25 113Z"
      />
      <g transform="matrix(.88 .08 -.03 1 19 44)"><use href="#pane" /></g>
      <g transform="matrix(1.08 .09 -.02 1.07 166 60)"><use href="#pane" /></g>
      <path fill="none" stroke="#7b8fa6" stroke-width="3" d="M126 110L137 92Q146 78 156 97L166 122" />
      <path fill="none" stroke="#74ffe0" stroke-linecap="round" stroke-width="3" d="M294 62L303 63" />
      <circle cx="18" cy="39" r="3" fill="#050e20" stroke="#7399ab" />
    </g>
  </svg>
</template>
