# Plume Linux — deux versions : Alpine (musl) et Void (glibc)
ARCH ?= x86_64

.PHONY: iso depot run test vm vm-live clean iso-void depot-void test-void test-void-usage test-void-energie test-void-wifi test-void-windows release isos vm-void vm-live-void run-void

depot:          ## Construit le dépôt .apk Plume signé dans out/depot/ (via Docker)
	./build/depot.sh

iso: depot      ## Construit l'ISO dans out/ (via Docker), avec le dépôt Plume
	ARCH=$(ARCH) ./build/build-iso.sh

depot-void:     ## Dépôt .xbps Plume signé (Void, glibc) dans out/depot-void/
	./void/depot.sh

iso-void:       ## ISO Plume Void (glibc) dans out/, bureau inclus (via Docker)
	./void/build-iso.sh

isos: iso iso-void  ## Les deux ISO

release:        ## Prépare la mise en téléchargement des deux ISO (GitHub Releases)
	./build/publier-release.sh

# un par un ; « make -j3 test-void » lance ensemble les trois derniers (il faut alors 9 Go de mémoire libre)
test-void: test-void-usage test-void-energie test-void-wifi test-void-windows   ## Tests de Plume Void en VM
test-void-usage:      ## … installation, services, session, retour en arrière, démarrage BIOS et UEFI
	./tests/vm-test-void.sh
test-void-energie: test-void-usage    ## … veille, batterie vide, veille prolongée
	./tests/vm-energie-void.sh
test-void-wifi: test-void-usage       ## … partage de connexion, avec un faux téléphone
	./tests/vm-wifi-void.sh
test-void-windows: test-void-usage    ## … à côté de Windows, Secure Boot
	./tests/vm-windows-void.sh

vm-void:        ## VM graphique (VNC) sur le disque installé par `make test-void`
	PLUME=void ./tests/vm-gui.sh disk

vm-live-void:   ## VM graphique (VNC) sur l'ISO live Void
	PLUME=void ./tests/vm-gui.sh live

run-void:       ## Teste l'ISO Void dans QEMU (fenêtre)
	PLUME=void ./build/run-qemu.sh

run:            ## Teste l'ISO dans QEMU
	./build/run-qemu.sh

vm:             ## VM graphique (VNC) sur le disque installé par `make test`
	./tests/vm-gui.sh disk

vm-live:        ## VM graphique (VNC) sur l'ISO live
	./tests/vm-gui.sh live

clean:
	rm -rf out

test:           ## Test automatique complet dans une VM (Docker + QEMU)
	./tests/vm-test.sh
