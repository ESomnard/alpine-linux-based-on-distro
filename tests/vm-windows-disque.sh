#!/bin/sh
# (voir vm-windows-void.sh) — un disque comme celui d'un PC sous Windows 11, et ses empreintes
#   vm-windows-disque.sh IMAGE            le crée
#   vm-windows-disque.sh --empreintes IMAGE   partitions (place, type) et contenu des partitions de Windows
set -eu
if [ "$1" = --empreintes ]; then
	D=$2
	sgdisk -p "$D" | awk '$1 ~ /^[1-4]$/'
	for n in 2 3 4; do
		deb=$(sgdisk -i $n "$D" | awk '/First sector/ {print $3}') fin=$(sgdisk -i $n "$D" | awk '/Last sector/ {print $3}')
		echo "partition $n : $(dd if="$D" bs=1M iflag=skip_bytes,count_bytes skip=$((deb * 512)) count=$(((fin - deb + 1) * 512)) status=none | sha256sum | cut -c1-32)"
	done
	deb=$(sgdisk -i 1 "$D" | awk '/First sector/ {print $3}')
	for f in EFI/Microsoft/Boot/bootmgfw.efi EFI/Microsoft/Boot/BCD EFI/Boot/bootx64.efi; do
		echo "$f : $(mtype -i "$D@@$((deb * 512))" "::/$f" | sha256sum | cut -c1-32)"
	done
	exit 0
fi
D=$1 T=$(mktemp -d)
truncate -s 40G "$D"
sgdisk -n1:0:+100M -t1:ef00 -c1:"EFI system partition" -n2:0:+16M -t2:0c01 -c2:"Microsoft reserved partition" \
	-n3:0:+2G -t3:0700 -c3:"Basic data partition" -n4:-600M:0 -t4:2700 -c4:"Recuperation" "$D" >/dev/null
poser() { # poser N IMAGE : le contenu d'une partition
	deb=$(sgdisk -i "$1" "$D" | awk '/First sector/ {print $3}')
	dd if="$2" of="$D" bs=1M oflag=seek_bytes seek=$((deb * 512)) conv=notrunc,sparse status=none
}
# chargeur de « Windows » : il affiche un message sur la console, puis éteint
# (modules dans l'image et --disable-shim-lock : une fois signé, il marche aussi avec Secure Boot actif)
printf 'echo "FAUX-WINDOWS-DEMARRE"\nsleep 3\nhalt\n' > "$T/faux.cfg"
grub-mkstandalone -O x86_64-efi -o "$T/bootmgfw.efi" --disable-shim-lock --modules="normal echo sleep halt" --install-modules="normal echo sleep halt" --locales= --fonts= --themes= \
	"boot/grub/grub.cfg=$T/faux.cfg" >/dev/null 2>&1
truncate -s 100M "$T/esp" && mkfs.vfat -F 32 -n SYSTEM "$T/esp" >/dev/null
mmd -i "$T/esp" ::/EFI ::/EFI/Microsoft ::/EFI/Microsoft/Boot ::/EFI/Boot
mcopy -i "$T/esp" "$T/bootmgfw.efi" ::/EFI/Microsoft/Boot/bootmgfw.efi
mcopy -i "$T/esp" "$T/bootmgfw.efi" ::/EFI/Boot/bootx64.efi
{ printf regf; head -c 28668 /dev/zero; } > "$T/BCD" && mcopy -i "$T/esp" "$T/BCD" ::/EFI/Microsoft/Boot/BCD   # os-prober le cherche
truncate -s 2G "$T/c" && mkntfs -F -Q -q -L Windows "$T/c" >/dev/null 2>&1
echo "mes documents Windows" > "$T/temoin.txt" && ntfscp "$T/c" "$T/temoin.txt" temoin.txt 2>/dev/null
# Windows éteint avec le « démarrage rapide » (réglage d'origine) : son disque est resté ouvert
{ printf hibr; head -c 65532 /dev/zero; } > "$T/veille" && ntfscp "$T/c" "$T/veille" hiberfil.sys 2>/dev/null
truncate -s 600M "$T/r" && mkntfs -F -Q -q -L Recovery "$T/r" >/dev/null 2>&1
poser 1 "$T/esp"; poser 3 "$T/c"; poser 4 "$T/r"
rm -rf "$T"
