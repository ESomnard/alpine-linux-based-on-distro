# page « Partage de connexion » : interrupteur, QR code, appareils (faux plume-partage ; le vrai : vm-wifi-void.sh)
command -v zbarimg >/dev/null && command -v qrencode >/dev/null || xbps-install -Sy qrencode zbar > /dev/null 2>&1 || ko "paquets"
cat > /usr/bin/plume-partage <<'P'
#!/bin/sh
case "${1:-}" in
demarrer) read -r m; printf '{"nom": "%s", "mdp": "%s"}' "$2" "$m" > /etc/plume/partage.json; touch /tmp/partage-actif; echo "Partage actif : réseau « $2 » (Internet par eth0)." ;;
arreter) rm -f /tmp/partage-actif; echo "Partage arrêté, le wifi redevient normal." ;;
*) [ -f /tmp/partage-actif ] && printf 'Partage : ACTIF\nRéseau : x\nInternet par : eth0\nAppareils :\n  192.168.73.12  Pixel-8\n  192.168.73.31  portable-lea\n' || echo "Partage : INACTIF" ;;
esac
P
printf '#!/bin/sh\nexec "$@"\n' > /usr/bin/plume-admin; chmod 755 /usr/bin/plume-partage /usr/bin/plume-admin; mkdir -p /etc/plume; chmod 777 /etc/plume
pose() { [ -f /tmp/partage-actif ]; }
retire() { ! pose; }
run "plume-systeme partage > /tmp/partage.log 2>&1 &"; att 15 titre plume-systeme "Partage de connexion" && ok "page ouverte" || ko "page"
sleep 1.5; photo arrete
clic 1216 146; att 6 pose && ok "interrupteur : partage démarré" || ko "interrupteur"
sleep 1.5; photo actif
M=$(jq -r .mdp /etc/plume/partage.json) N=$(jq -r .nom /etc/plume/partage.json)
[ "${#M}" = 10 ] && [ "$N" = "Plume plume-essai" ] && ok "nom et mot de passe proposés : $N" || ko "réglages : $N / $M"
L=$(zbarimg -q --raw "/out/partage-actif.png" 2>/dev/null || true)
[ "$L" = "WIFI:T:WPA;S:Plume plume-essai;P:$M;;" ] && ok "QR code lisible par un téléphone" || ko "QR code : « $L »"
clic 1216 146; att 6 retire && ok "interrupteur, encore : partage arrêté" || ko "arrêt"
