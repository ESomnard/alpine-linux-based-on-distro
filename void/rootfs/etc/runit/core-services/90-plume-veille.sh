# Plume — veille prolongée : une image laissée par un démarrage sans reprise est jetée. Reprise plus tard,
# avec un disque qui a changé entre-temps, elle l'abîmerait. (Lu par runit au démarrage ; vide si inactif.)
[ ! -f /etc/plume/veille-prolongee ] || plume-veille-prolongee perimer
