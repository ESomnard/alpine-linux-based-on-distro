"""
Plume — génère les logos des applis Plume (void/icones/plume-*.svg).
  python3 void/icones/generer.py void/icones
"""
import os, sys
OUT = sys.argv[1]
# fond : carré arrondi 112 px dans 128, dégradé propre à l'appli, reflet en haut, liseré clair
def icon(name, c1, c2, body, angle=(0, 0, 1, 1)):
    x1, y1, x2, y2 = angle
    svg = f'''<svg xmlns="http://www.w3.org/2000/svg" width="128" height="128" viewBox="0 0 128 128">
  <!-- Plume Linux — icône « {name} » -->
  <defs>
    <linearGradient id="f" x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}">
      <stop offset="0" stop-color="{c1}"/><stop offset="1" stop-color="{c2}"/>
    </linearGradient>
    <linearGradient id="r" x1="0" y1="0" x2="0" y2="1">
      <stop offset="0" stop-color="#fff" stop-opacity=".28"/><stop offset=".5" stop-color="#fff" stop-opacity="0"/>
    </linearGradient>
    <filter id="o" x="-20%" y="-20%" width="140%" height="140%">
      <feGaussianBlur in="SourceAlpha" stdDeviation="2.2"/><feOffset dy="2.5" result="b"/>
      <feComponentTransfer><feFuncA type="linear" slope=".35"/></feComponentTransfer>
      <feMerge><feMergeNode/><feMergeNode in="SourceGraphic"/></feMerge>
    </filter>
  </defs>
  <rect x="8" y="8" width="112" height="112" rx="27" fill="url(#f)"/>
  <rect x="8" y="8" width="112" height="112" rx="27" fill="url(#r)"/>
  <rect x="8.75" y="8.75" width="110.5" height="110.5" rx="26.3" fill="none" stroke="#fff" stroke-opacity=".22" stroke-width="1.5"/>
  <g filter="url(#o)" fill="none" stroke="#fff" stroke-width="7" stroke-linecap="round" stroke-linejoin="round">
{body}
  </g>
</svg>
'''
    open(os.path.join(OUT, name + '.svg'), 'w').write(svg)

W = '#fff'
icon('plume-wifi', '#1e7bff', '#00d2ff', '''    <path d="M30 56a48 48 0 0 1 68 0"/>
    <path d="M40 67a34 34 0 0 1 48 0"/>
    <path d="M50 78a20 20 0 0 1 28 0"/>
    <circle cx="64" cy="90" r="5.5" fill="#fff" stroke="none"/>''')
icon('plume-son', '#ff3d71', '#ffa040', '''    <path d="M34 54h12l16-14v48L46 74H34z" fill="#fff"/>
    <path d="M74 52a17 17 0 0 1 0 24"/>
    <path d="M83 43a30 30 0 0 1 0 42"/>''')
icon('plume-bluetooth', '#3d4dff', '#00aaff', '''    <path d="M46 46l36 34-18 16V32l18 16-36 34"/>''')
icon('plume-fonds', '#8e2de2', '#ff6ec4', '''    <path d="M64 30c-19 0-34 14-34 32s14 34 32 34c6 0 8-4 6-8s0-8 5-8h9c9 0 16-7 16-16 0-19-15-34-34-34z" fill="#fff" fill-opacity=".18"/>
    <circle cx="48" cy="54" r="5.5" fill="#ffd34e" stroke="none"/>
    <circle cx="64" cy="44" r="5.5" fill="#4fe0a4" stroke="none"/>
    <circle cx="80" cy="54" r="5.5" fill="#4fb8e0" stroke="none"/>
    <circle cx="46" cy="72" r="5.5" fill="#ff5470" stroke="none"/>''')
icon('plume-logitheque', '#00c9a7', '#0077ff', '''    <path d="M38 50h52l-4 42H42z" fill="#fff" fill-opacity=".18"/>
    <path d="M50 50v-6a14 14 0 0 1 28 0v6"/>
    <path d="M64 60v20M56 72l8 8 8-8"/>''')
icon('plume-term', '#2b3442', '#0b1220', '''    <path d="M38 50l14 13-14 13" stroke="#4fe0a4"/>
    <path d="M60 80h28" stroke="#4fe0a4"/>''')
icon('plume-pilotage', '#0f2a4a', '#0a5c8a', '''    <path d="M34 82a34 34 0 1 1 60 0" stroke="#7fe3ff"/>
    <path d="M64 74l16-20" stroke="#fff"/>
    <circle cx="64" cy="74" r="6" fill="#fff" stroke="none"/>
    <path d="M44 62h0M54 50h0M74 50h0M84 62h0" stroke="#7fe3ff" stroke-width="5"/>''')
icon('plume-lanceur', '#3a4352', '#121722', '''    <circle cx="42" cy="42" r="7" fill="#ff5f57" stroke="none"/>
    <circle cx="64" cy="42" r="7" fill="#febc2e" stroke="none"/>
    <circle cx="86" cy="42" r="7" fill="#28c840" stroke="none"/>
    <circle cx="42" cy="64" r="7" fill="#4fb8e0" stroke="none"/>
    <circle cx="64" cy="64" r="7" fill="#b07cff" stroke="none"/>
    <circle cx="86" cy="64" r="7" fill="#ff6ec4" stroke="none"/>
    <circle cx="42" cy="86" r="7" fill="#4fe0a4" stroke="none"/>
    <circle cx="64" cy="86" r="7" fill="#ffa040" stroke="none"/>
    <circle cx="86" cy="86" r="7" fill="#fff" stroke="none"/>''')
icon('plume-ecrans', '#2563eb', '#7c3aed', '''    <rect x="30" y="36" width="68" height="44" rx="6" fill="#fff" fill-opacity=".18"/>
    <path d="M64 80v12M48 94h32"/>''')
icon('plume-vpn', '#047857', '#22c55e', '''    <path d="M64 30l28 10v20c0 18-12 31-28 38-16-7-28-20-28-38V40z" fill="#fff" fill-opacity=".18"/>
    <rect x="52" y="60" width="24" height="18" rx="3" fill="#fff" stroke="none"/>
    <path d="M57 60v-5a7 7 0 0 1 14 0v5" stroke-width="5"/>''')
icon('plume-batterie', '#65c80d', '#0f9d58', '''    <rect x="28" y="46" width="64" height="36" rx="8"/>
    <path d="M98 58v12" stroke-width="8"/>
    <path d="M64 50l-10 15h12l-8 13" stroke-width="6"/>''')
icon('plume-style', '#0f6fd6', '#3fc7b0', '''    <rect x="28" y="34" width="72" height="56" rx="8" fill="#fff" fill-opacity=".14"/>
    <path d="M29 78h70v5a7 7 0 0 1-7 7H36a7 7 0 0 1-7-7z" fill="#fff" stroke="none"/>
    <path d="M54 84h0M64 84h0M74 84h0" stroke="#0f6fd6" stroke-width="6"/>''')
icon('plume-nuit', '#1e1b4b', '#6d28d9', '''    <path d="M76 34a30 30 0 1 0 18 46 24 24 0 0 1-18-46z" fill="#ffd772" stroke="#ffd772" stroke-width="3"/>
    <path d="M86 38l2 5 5 2-5 2-2 5-2-5-5-2 5-2z" fill="#fff" stroke="none"/>
    <circle cx="96" cy="58" r="2.5" fill="#fff" stroke="none"/>''', (0, 1, 1, 0))
icon('plume-veille', '#334155', '#0f766e', '''    <rect x="30" y="38" width="68" height="44" rx="6" fill="#fff" fill-opacity=".14"/>
    <path d="M52 94h24M64 82v12"/>
    <path d="M56 50h16l-16 20h16" stroke-width="6"/>''')
icon('plume-visio', '#f43f5e', '#6d28d9', '''    <rect x="28" y="34" width="72" height="50" rx="8" fill="#fff" fill-opacity=".16"/>
    <path d="M50 98h28"/>
    <path d="M64 72V48M53 58l11-11 11 11" stroke-width="7"/>''')
icon('plume-sauvegarde', '#f59e0b', '#ef4444', '''    <path d="M44 80a16 16 0 0 1-2-32 22 22 0 0 1 42-4 18 18 0 0 1 4 36z" fill="#fff" fill-opacity=".18"/>
    <path d="M64 88V60M54 70l10-10 10 10"/>''')
icon('plume-accessibilite', '#0ea5e9', '#2563eb', '''    <circle cx="64" cy="64" r="34" stroke-width="5"/>
    <circle cx="64" cy="44" r="6" fill="#fff" stroke="none"/>
    <path d="M44 56l20 4 20-4M64 60v14M64 74l-10 16M64 74l10 16" stroke-width="6"/>''')
icon('plume-retour', '#14b8a6', '#0e5c8a', '''    <path d="M38 64a26 26 0 1 0 8-19"/>
    <path d="M44 32v14h14"/>
    <path d="M64 50v15l10 7" stroke-width="6"/>''')
icon('plume-raccourcis', '#64748b', '#273244', '''    <rect x="28" y="42" width="72" height="46" rx="8" fill="#fff" fill-opacity=".14"/>
    <path d="M40 56h0M52 56h0M64 56h0M76 56h0M88 56h0M46 68h0M58 68h0M70 68h0M82 68h0" stroke-width="7"/>
    <path d="M48 78h32" stroke-width="6"/>''')
icon('plume-notifications', '#f43f5e', '#f97316', '''    <path d="M64 32c-13 0-22 10-22 23v14l-7 11h58l-7-11V55c0-13-9-23-22-23z" fill="#fff" fill-opacity=".18"/>
    <path d="M56 88a8 8 0 0 0 16 0"/>
    <circle cx="86" cy="40" r="8" fill="#fff" stroke="none"/>''')
icon('plume-parametres', '#8e9aab', '#3b4557', '''    <circle cx="64" cy="64" r="13" stroke-width="7"/>
    <path d="M64 30v10M64 88v10M30 64h10M88 64h10M40 40l7 7M81 81l7 7M40 88l7-7M81 47l7-7" stroke-width="8"/>
    <circle cx="64" cy="64" r="26" stroke-width="6"/>''')
icon('plume-taches', '#0ea5a4', '#1e3a8a', '''    <rect x="30" y="36" width="68" height="50" rx="7" stroke-width="6"/>
    <path d="M38 70l9-10 8 6 10-16 9 12 8-6" stroke-width="6"/>
    <path d="M52 98h24M64 86v12" stroke-width="6"/>''')
icon('plume-capture', '#6366f1', '#0ea5e9', '''    <path d="M30 44v-8a6 6 0 0 1 6-6h8M84 30h8a6 6 0 0 1 6 6v8M98 84v8a6 6 0 0 1-6 6h-8M44 98h-8a6 6 0 0 1-6-6v-8" stroke-width="6"/>
    <circle cx="52" cy="76" r="8" stroke-width="5"/><circle cx="76" cy="76" r="8" stroke-width="5"/>
    <path d="M57 70l21-30M71 70L50 40" stroke-width="5"/>''')
icon('plume-transfert', '#22c55e', '#0369a1', '''    <path d="M36 52h52M74 38l14 14-14 14" stroke-width="7"/>
    <path d="M92 78H40M54 64L40 78l14 14" stroke-width="7"/>''', (0, 1, 1, 0))
icon('plume-convert', '#f43f5e', '#7c3aed', '''    <path d="M36 32h22l12 12v22H36z" fill="#fff" fill-opacity=".18" stroke-width="6"/>
    <path d="M78 58h14v38H58V82" stroke-width="6"/>
    <path d="M70 78h12M77 71l7 7-7 7" stroke-width="5"/>''')
icon('plume-ecrire', '#2563eb', '#1e3a8a', '''    <path d="M38 30h36l16 16v52H38z" fill="#fff" fill-opacity=".18" stroke-width="6"/>
    <path d="M50 58h28M50 71h28M50 84h16" stroke-width="6"/>''')
icon('plume-maj', '#10b981', '#0e7490', '''    <circle cx="64" cy="64" r="32" stroke-width="6"/>
    <path d="M64 82V48M50 60l14-14 14 14"/>''')
icon('plume-corbeille', '#9aa5b4', '#4b5563', '''    <path d="M40 46h48l-4 46a6 6 0 0 1-6 5H50a6 6 0 0 1-6-5z" fill="#fff" fill-opacity=".16"/>
    <path d="M34 46h60M54 46v-8h20v8M54 58v28M64 58v28M74 58v28" stroke-width="6"/>''')
icon('plume-corbeille-pleine', '#9aa5b4', '#4b5563', '''    <path d="M40 54h48l-4 38a6 6 0 0 1-6 5H50a6 6 0 0 1-6-5z" fill="#fff" fill-opacity=".16"/>
    <path d="M48 52l6-18 14 6M66 50l12-16 10 10" stroke-width="5"/>
    <path d="M34 54h60M54 64v24M64 64v24M74 64v24" stroke-width="6"/>''')
icon('plume-bienvenue', '#ff8a00', '#e52e71', '''    <path d="M64 30l9 19 21 3-15 15 4 21-19-10-19 10 4-21-15-15 21-3z" fill="#fff" fill-opacity=".22"/>
    <path d="M64 30l9 19 21 3-15 15 4 21-19-10-19 10 4-21-15-15 21-3z" stroke-width="6"/>''')
icon('plume-heure', '#2563eb', '#7c3aed', '''    <circle cx="64" cy="64" r="32" stroke-width="6"/>
    <path d="M64 44v22l14 9"/>''')
icon('plume-rapport', '#f59e0b', '#dc2626', '''    <path d="M64 32l34 60H30z" fill="#fff" fill-opacity=".18" stroke-width="6"/>
    <path d="M64 54v18"/>
    <circle cx="64" cy="82" r="4.5" fill="#fff" stroke="none"/>''')
icon('plume-dev', '#0f172a', '#4338ca', '''    <path d="M48 46L30 64l18 18" stroke="#a5b4fc"/>
    <path d="M80 46l18 18-18 18" stroke="#a5b4fc"/>
    <path d="M70 38L58 90" stroke="#fff"/>''')
icon('plume-systeme', '#64748b', '#1e3a5f', '''    <path d="M34 46h60M34 64h60M34 82h60" stroke-width="6" stroke-opacity=".55"/>
    <circle cx="52" cy="46" r="8" fill="#fff" stroke="none"/><circle cx="78" cy="64" r="8" fill="#fff" stroke="none"/>
    <circle cx="46" cy="82" r="8" fill="#fff" stroke="none"/>''')
icon('plume-comptes', '#3b82f6', '#4338ca', '''    <circle cx="64" cy="50" r="14" fill="#fff" fill-opacity=".18"/>
    <path d="M36 94c2-17 14-25 28-25s26 8 28 25" fill="#fff" fill-opacity=".18"/>''')
icon('plume-defaut', '#0ea5a4', '#1d4ed8', '''    <rect x="34" y="34" width="60" height="60" rx="12" fill="#fff" fill-opacity=".14" stroke-width="6"/>
    <path d="M50 65l10 10 19-22"/>''')
icon('plume-demarrage', '#f97316', '#be123c', '''    <path d="M64 30v30"/>
    <path d="M46 42a30 30 0 1 0 36 0"/>''')
icon('plume-stockage', '#8b5cf6', '#1e40af', '''    <rect x="30" y="38" width="68" height="22" rx="7" fill="#fff" fill-opacity=".18" stroke-width="6"/>
    <rect x="30" y="68" width="68" height="22" rx="7" fill="#fff" fill-opacity=".18" stroke-width="6"/>
    <path d="M44 49h0M44 79h0M74 49h10M74 79h10" stroke-width="6"/>''')
icon('plume-imprimantes', '#38bdf8', '#334155', '''    <path d="M44 50V32h40v18" stroke-width="6"/>
    <rect x="30" y="50" width="68" height="30" rx="8" fill="#fff" fill-opacity=".16" stroke-width="6"/>
    <path d="M46 70h36v26H46z" fill="#fff" fill-opacity=".3" stroke-width="6"/><path d="M84 61h0" stroke-width="7"/>''')
icon('plume-clavier', '#475569', '#0369a1', '''    <rect x="28" y="44" width="72" height="42" rx="8" fill="#fff" fill-opacity=".14" stroke-width="6"/>
    <path d="M42 57h0M54 57h0M66 57h0M78 57h0M88 57h0" stroke-width="6"/><path d="M48 73h32" stroke-width="6"/>''')
icon('plume-souris', '#0891b2', '#334155', '''    <rect x="44" y="30" width="40" height="66" rx="20" fill="#fff" fill-opacity=".16" stroke-width="6"/>
    <path d="M64 44v12" stroke-width="6"/>''')
icon('plume-partage', '#14b8a6', '#0f766e', '''    <path d="M36 88h56" stroke-width="7"/><path d="M64 88V66"/><circle cx="64" cy="58" r="7" fill="#fff" stroke="none"/>
    <path d="M48 70a20 20 0 0 1 0-24M80 70a20 20 0 0 0 0-24" stroke-width="6"/>
    <path d="M37 79a34 34 0 0 1 0-42M91 79a34 34 0 0 0 0-42" stroke-width="6" stroke-opacity=".7"/>''')
icon('plume-parefeu', '#ef4444', '#9f1239', '''    <path d="M64 30l28 10v20c0 18-12 31-28 38-16-7-28-20-28-38V40z" fill="#fff" fill-opacity=".18"/>
    <path d="M52 63l9 9 16-18" stroke-width="6"/>''')
icon('plume-apropos', '#38bdf8', '#1e3a8a', '''    <circle cx="64" cy="64" r="32" stroke-width="6"/>
    <path d="M64 60v20"/><circle cx="64" cy="47" r="4.5" fill="#fff" stroke="none"/>''')
icon('plume-calc', '#f59e0b', '#c2410c', '''    <rect x="38" y="28" width="52" height="72" rx="9" fill="#fff" fill-opacity=".16" stroke-width="6"/>
    <path d="M50 44h28" stroke-width="7"/>
    <path d="M51 62h0M64 62h0M77 62h0M51 75h0M64 75h0M77 75h0M51 88h0M64 88h0M77 88h0" stroke-width="7"/>''')
icon('plume-horloge', '#111827', '#4338ca', '''    <circle cx="64" cy="68" r="28" stroke-width="6"/>
    <path d="M64 52v17l11 7" stroke-width="6"/><path d="M38 40l-8 8M90 40l8 8" stroke="#ffd772"/>''')
icon('plume-notes', '#facc15', '#d97706', '''    <path d="M36 32h56v42L74 96H36z" fill="#fff" fill-opacity=".25" stroke-width="6"/>
    <path d="M92 74H74v22" stroke-width="6"/><path d="M48 50h32M48 64h22" stroke-width="6"/>''')
icon('plume-centre', '#22d3ee', '#4f46e5', '''    <rect x="30" y="34" width="68" height="26" rx="13" stroke-width="6"/>
    <circle cx="84" cy="47" r="7" fill="#fff" stroke="none"/>
    <rect x="30" y="70" width="68" height="26" rx="13" stroke-width="6"/>
    <circle cx="44" cy="83" r="7" fill="#fff" stroke="none"/>''')
icon('plume-presse-papiers', '#a855f7', '#1d4ed8', '''    <rect x="36" y="38" width="56" height="60" rx="8" fill="#fff" fill-opacity=".16" stroke-width="6"/>
    <path d="M52 38v-6h24v6" stroke-width="7"/><path d="M50 58h28M50 71h28M50 84h16" stroke-width="6"/>''')
icon('plume-emojis', '#fbbf24', '#f97316', '''    <circle cx="64" cy="64" r="32" fill="#fff" fill-opacity=".2" stroke-width="6"/>
    <path d="M53 55h0M75 55h0" stroke-width="9"/><path d="M50 73c7 11 21 11 28 0" stroke-width="6"/>''')
icon('plume-ouvrir', '#10b981', '#1e40af', '''    <path d="M36 50l28-14 28 14v30L64 94 36 80z" fill="#fff" fill-opacity=".16" stroke-width="6"/>
    <path d="M36 50l28 14 28-14M64 64v30" stroke-width="6"/>''')
print(len(os.listdir(OUT)), 'icônes')
