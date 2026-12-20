"""Plume Convert — synthèse vocale Piper, lancée par parole.py avec le Python de
~/.local/share/plume-convert/venv (piper-tts, lameenc). Rien ne passe par Internet,
sauf le téléchargement d'une voix la première fois qu'on l'utilise.

Entrée (JSON sur stdin) : {"lignes": [...], "voix": [["fr_FR-siwis-medium", null], ...],
  "vitesse": 1.0, "pause": 0.6, "sortie": "x.mp3", "dossier_voix": "..."}
Sortie (une ligne par étape) : « voix NOM » (téléchargement), « ligne I N », « fini ».
"""
import json
import sys
import wave
from pathlib import Path

import numpy as np
from piper_tts import PiperVoice, SynthesisConfig
from piper_tts.download_voices import download_voice

TAUX = 22050  # fréquence commune : les voix « low » sont à 16 kHz, les « medium » à 22,05 kHz


def dire(*mots):
    print(*mots, flush=True)


def charger(modele, locuteur, dossier):
    onnx = dossier / f"{modele}.onnx"
    if not onnx.exists():
        dire("voix", modele)
        dossier.mkdir(parents=True, exist_ok=True)
        download_voice(modele, dossier)
    voix = PiperVoice.load(onnx)
    return voix, (voix.config.speaker_id_map or {}).get(locuteur) if locuteur else None


def morceau(voix, ident, texte, vitesse):
    """la réplique, en entiers 16 bits à TAUX Hz"""
    parties = []
    for c in voix.synthesize(texte, SynthesisConfig(speaker_id=ident, length_scale=1 / vitesse)):
        a = c.audio_int16_array.astype(np.float32)
        if c.sample_rate != TAUX:
            n = int(len(a) * TAUX / c.sample_rate)
            a = np.interp(np.linspace(0, len(a) - 1, n), np.arange(len(a)), a)
        parties.append(a)
    return np.concatenate(parties).astype(np.int16) if parties else np.zeros(0, np.int16)


def main():
    d = json.load(sys.stdin)
    dossier = Path(d["dossier_voix"])
    cache = {}
    voix = []
    for modele, locuteur in d["voix"]:
        if modele not in cache:
            cache[modele] = charger(modele, None, dossier)[0]
        v = cache[modele]
        voix.append((v, (v.config.speaker_id_map or {}).get(locuteur) if locuteur else None))
    silence = np.zeros(int(d.get("pause", 0.6) * TAUX), np.int16)
    tout = []
    n = len(d["lignes"])
    for i, texte in enumerate(d["lignes"]):
        tout.append(morceau(*voix[i % len(voix)], texte, d.get("vitesse", 1.0)))
        if i < n - 1:
            tout.append(silence)
        dire("ligne", i + 1, n)
    pcm = np.concatenate(tout).tobytes()

    sortie = d["sortie"]
    if sortie.lower().endswith(".wav"):
        with wave.open(sortie, "wb") as w:
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(TAUX)
            w.writeframes(pcm)
    else:
        import lameenc
        enc = lameenc.Encoder()
        enc.set_bit_rate(96)
        enc.set_in_sample_rate(TAUX)
        enc.set_channels(1)
        enc.set_quality(2)
        with open(sortie, "wb") as f:
            f.write(enc.encode(pcm) + enc.flush())
    dire("fini")


if __name__ == "__main__":
    main()
