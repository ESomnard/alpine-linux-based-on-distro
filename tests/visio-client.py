#!/usr/bin/python3 -I
"""
Demande un partage d'écran au portail, comme un navigateur quand on clique sur « Partager l'écran ».
  visio-client.py SOURCES IMAGE SECONDES [deux]     SOURCES : 1 écran, 2 fenêtre, 3 les deux
Écrit « partage SOURCE » (1 écran, 2 fenêtre) ou « refusé », enregistre ce que les autres verraient dans IMAGE,
garde le partage SECONDES secondes, et écrit « coupé » si le système y met fin avant.
Avec « deux », il partage deux fois, comme Chrome : pour son aperçu, puis pour l'appel (« repris SOURCE »), avec le
jeton reçu la première fois. L'image est alors celle du deuxième partage.
"""
import os
import subprocess
import sys
import time

from gi.repository import Gio, GLib

sources, image, secondes = int(sys.argv[1]), sys.argv[2], int(sys.argv[3])
NOM, CHEMIN, ECRAN = "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop", "org.freedesktop.portal.ScreenCast"
bus = Gio.bus_get_sync(Gio.BusType.SESSION)
moi = bus.get_unique_name()[1:].replace(".", "_")
boucle = GLib.MainLoop()
demandes = 0


def demande(methode, forme, avant, options):
    """une demande au portail, puis sa réponse (un signal)"""
    global demandes
    demandes += 1
    jeton, reponse = f"essai{demandes}", []
    bus.signal_subscribe(NOM, "org.freedesktop.portal.Request", "Response", f"{CHEMIN}/request/{moi}/{jeton}", None, 0,
                         lambda *a: (reponse.append(a[5].unpack()), boucle.quit()))
    options = dict(options, handle_token=GLib.Variant("s", jeton))
    bus.call_sync(NOM, CHEMIN, ECRAN, methode, GLib.Variant(forme, (*avant, options)), None, 0, 30000)
    if not reponse:
        boucle.run()
    code, donnees = reponse[0]
    if code:
        print("refusé", methode, code, flush=True)
        sys.exit(3)
    return donnees


def partager(**options):
    session = demande("CreateSession", "(a{sv})", (), {"session_handle_token": GLib.Variant("s", f"essai{demandes}")})["session_handle"]
    demande("SelectSources", "(oa{sv})", (session,), {"types": GLib.Variant("u", sources), "persist_mode": GLib.Variant("u", 1), **options})
    donnees = demande("Start", "(osa{sv})", (session, ""), {})
    return session, *donnees["streams"][0], donnees.get("restore_token", "")


session, noeud, details, jeton = partager()
print("partage", details.get("source_type"), flush=True)
if "deux" in sys.argv[4:]:
    session, noeud, details, jeton = partager(restore_token=GLib.Variant("s", jeton))
    print("repris", details.get("source_type"), flush=True)
rendu, fds = bus.call_with_unix_fd_list_sync(NOM, CHEMIN, ECRAN, "OpenPipeWireRemote", GLib.Variant("(oa{sv})", (session, {})),
                                             None, 0, 10000, None)
fd = fds.get(rendu.unpack()[0])
os.set_inheritable(fd, True)
journal = open(image + ".txt", "w")     # identity y décrit chaque image reçue, recadrage compris (GstVideoCropMeta)
lecteur = subprocess.Popen(["gst-launch-1.0", "-v", "pipewiresrc", f"fd={fd}", f"path={noeud}", "!", "identity", "silent=false", "!",
                            "videoconvert", "!", "pngenc", "snapshot=false", "!", "multifilesink", f"location={image}"],
                           pass_fds=[fd], stdout=journal, stderr=subprocess.DEVNULL)
fin = time.monotonic() + 15
while not (os.path.exists(image) and os.path.getsize(image)) and time.monotonic() < fin:
    time.sleep(0.1)
print("image", os.path.getsize(image) if os.path.exists(image) else "aucune", flush=True)
bus.signal_subscribe(NOM, "org.freedesktop.portal.Session", "Closed", session, None, 0,
                     lambda *_: (print("coupé", flush=True), boucle.quit()))
GLib.timeout_add_seconds(secondes, boucle.quit)
boucle.run()
lecteur.kill()
print("fini", flush=True)
