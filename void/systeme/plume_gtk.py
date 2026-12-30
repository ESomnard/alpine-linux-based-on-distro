"""
plume_gtk — fenêtre commune des applis Plume en Python (GTK 3) : pastilles rouge / jaune / verte,
couleurs du thème, actions d'administrateur. Installé dans /usr/lib/plume.
"""
import os
import re
import subprocess
import threading

import gi
gi.require_version("Gdk", "3.0")
gi.require_version("Gtk", "3.0")
from gi.repository import Gdk, GLib, Gtk, Pango  # noqa: E402

CONF = os.path.join(os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config"), "plume")


def accent():
    """couleur choisie dans Apparence (plume-theme)"""
    try:
        with open(os.path.join(CONF, "theme.conf")) as f:
            for ligne in f:
                c = ligne.partition("=")[2].strip().lstrip("#")
                if ligne.startswith("accent=") and re.fullmatch(r"[0-9a-fA-F]{6}", c):
                    return "#" + c
    except OSError:
        pass
    return "#4fb8e0"


CSS = """
window, .fond { background: #050a10; color: #ffffff; font-family: Inter, "DejaVu Sans"; }
dialog, messagedialog { background: #08131d; color: #ffffff; font-family: Inter, "DejaVu Sans"; }
messagedialog .titlebar { background: #08131d; border: none; box-shadow: none; }
.dialog-action-box { padding: 6px 14px 14px; }
.dialog-action-box button { margin: 0 3px; }
headerbar { background: #08131d; border: none; border-bottom: 1px solid alpha(@plume, .25); box-shadow: none; min-height: 46px; }
headerbar .title { color: @plume; font-weight: bold; }
button.pastille { min-width: 13px; min-height: 13px; padding: 0; margin: 0 3px; border-radius: 50%; border: 1px solid;
  box-shadow: none; background-image: none; }
.rouge { background-color: #ff5f57; border-color: #e0443e; }
.jaune { background-color: #febc2e; border-color: #dea123; }
.verte { background-color: #28c840; border-color: #1aab29; }
.cote { background: #08131d; border-right: 1px solid alpha(@plume, .2); }
.cote list, .cote row { background: transparent; color: #cdeefc; }
.cote row { padding: 9px 16px; }
.cote row:selected { background: alpha(@plume, .22); color: white; }
.carte { background: alpha(@plume, .06); border: 1px solid alpha(@plume, .2); border-radius: 12px; padding: 12px 16px; }
.grand { font-size: 20px; font-weight: bold; }
.section { color: @plume; font-weight: bold; }
.doux { color: #9fc3d6; }
.ok { color: #5fd38d; }
.attention { color: #febc2e; }
.erreur { color: #ff6b6b; }
button.plat, combobox button, menubutton button, .dialog-action-box button { background: alpha(white, .07); background-image: none; color: white;
  border: 1px solid alpha(@plume, .4); border-radius: 8px; box-shadow: none; text-shadow: none; padding: 5px 14px; }
button.plat:hover, combobox button:hover, .dialog-action-box button:hover { background: alpha(white, .14); }
button.principal, button.plat:checked { background: alpha(@plume, .30); }
button.principal:hover { background: alpha(@plume, .48); }
button.danger { border-color: #ff6b6b; color: #ff9c9c; }
button:disabled { opacity: .4; }
entry, textview text, spinbutton { background: #0a1622; color: white; border-color: alpha(@plume, .35); }
switch:checked { background: @plume; }
scale highlight, progressbar progress { background: @plume; }
menu, .menu, popover { background: #08131d; color: white; }
"""


def style(widget, *classes):
    for c in classes:
        widget.get_style_context().add_class(c)
    return widget


def charger_css(plus=""):
    p = Gtk.CssProvider()
    p.load_from_data((f"@define-color plume {accent()};\n" + CSS + plus).encode())
    Gtk.StyleContext.add_provider_for_screen(Gdk.Screen.get_default(), p, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
    Gtk.Settings.get_default().set_property("gtk-application-prefer-dark-theme", True)


def texte(t, *classes, x=0.0, plier=True, balises=False):
    e = Gtk.Label(xalign=x, wrap=plier, wrap_mode=Pango.WrapMode.WORD_CHAR)
    e.set_markup(t) if balises else e.set_text(t)
    return style(e, *classes)


def bouton(t, clic, *classes, bulle=None):
    b = Gtk.Button(label=t, valign=Gtk.Align.CENTER, tooltip_text=bulle)
    b.connect("clicked", lambda _: clic())
    return style(b, "plat", *classes)


def commande(*args, entree=None, delai=20):
    """(code, sortie) ; jamais d'exception : 127 si le programme manque"""
    try:
        r = subprocess.run(args, input=entree, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                           timeout=delai, errors="replace", stdin=None if entree is not None else subprocess.DEVNULL)
        return r.returncode, r.stdout
    except subprocess.TimeoutExpired:
        return 124, "délai dépassé"
    except OSError as e:
        return 127, str(e)


def lancer(*args):
    """programme détaché de la fenêtre"""
    try:
        subprocess.Popen(args, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                         start_new_session=True)
        return True
    except OSError:
        return False


def en_fond(travail, fini=None):
    """travail() dans un fil, puis fini(résultat) dans la fenêtre"""
    def fil():
        r = travail()
        if fini:
            GLib.idle_add(lambda: fini(r) and False)
    threading.Thread(target=fil, daemon=True).start()


def admin(*args, entree=None, fini=None, delai=600):
    """commande en administrateur (plume-admin demande le mot de passe) ; fini(code, sortie)"""
    en_fond(lambda: commande("plume-admin", *args, entree=entree, delai=delai), (lambda r: fini(*r)) if fini else None)


class Fenetre(Gtk.ApplicationWindow):
    """fenêtre Plume : pastilles en haut à gauche (rouge fermer, jaune réduire, verte plein écran)"""

    def __init__(self, app, titre, icone, largeur=900, hauteur=640):
        super().__init__(application=app, title=titre, icon_name=icone)
        self.set_default_size(largeur, hauteur)
        self.barre = Gtk.HeaderBar(title=titre)
        boite = Gtk.Box(valign=Gtk.Align.CENTER)
        for couleur, bulle, clic in (("rouge", "Fermer", self.close),
                                     ("jaune", "Réduire", lambda: self.sway("move scratchpad")),
                                     ("verte", "Plein écran", lambda: self.sway("fullscreen toggle"))):
            b = style(Gtk.Button(tooltip_text=bulle, valign=Gtk.Align.CENTER, can_focus=False), "pastille", couleur)
            b.connect("clicked", lambda _, f=clic: f())
            boite.add(b)
        self.barre.pack_start(boite)
        # pas set_titlebar : GTK la cache en plein écran, et les pastilles avec
        self.set_decorated(False)
        prise = Gtk.EventBox()
        prise.add(self.barre)
        prise.connect("button-press-event", self.saisir)
        self._corps = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        self._corps.pack_start(prise, False, False, 0)
        super().add(self._corps)

    def add(self, widget):
        """le contenu, sous la barre"""
        self._corps.pack_start(widget, True, True, 0)

    def saisir(self, _, ev):
        """déplacer la fenêtre par sa barre (double-clic : plein écran)"""
        if ev.button != 1:
            return False
        if ev.type == Gdk.EventType.DOUBLE_BUTTON_PRESS:
            self.sway("fullscreen toggle")
        elif ev.type == Gdk.EventType.BUTTON_PRESS:
            self.begin_move_drag(ev.button, int(ev.x_root), int(ev.y_root), ev.time)
        return True

    def sway(self, cmd):
        lancer("swaymsg", "-q", f"[pid={os.getpid()}] {cmd}")

    def message(self, titre, detail="", erreur=False):
        d = Gtk.MessageDialog(transient_for=self, modal=True, buttons=Gtk.ButtonsType.OK, text=titre, secondary_text=detail,
                              message_type=Gtk.MessageType.ERROR if erreur else Gtk.MessageType.INFO)
        d.run()
        d.destroy()

    def question(self, titre, detail, oui="Continuer", non="Annuler"):
        d = Gtk.MessageDialog(transient_for=self, modal=True, message_type=Gtk.MessageType.QUESTION, text=titre, secondary_text=detail)
        d.add_button(non, 0)
        d.add_button(oui, 1)
        r = d.run()
        d.destroy()
        return r == 1


def application(ident, creer):
    """une seule fenêtre par appli : relancer la commande la ramène devant. creer(app, arguments)"""
    from gi.repository import Gio
    GLib.set_prgname(ident)
    app = Gtk.Application(application_id="org.plume." + ident.replace("plume-", "").replace("-", "_"),
                          flags=Gio.ApplicationFlags.HANDLES_COMMAND_LINE)

    def ligne(a, cl):
        args = cl.get_arguments()[1:]
        f = a.get_active_window()
        if not f:
            charger_css()
            f = creer(a, args)
            f.show_all()
        elif hasattr(f, "arguments"):
            f.arguments(args)
        f.present()
        return 0
    app.connect("command-line", ligne)
    return app
