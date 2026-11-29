/*
 * plume-taches — gestionnaire des tâches de Plume Void (Ctrl + Maj + Échap, comme sous Windows).
 * Ce fichier : ce que l'appli sait du système, lu dans /proc toutes les secondes (systeme.c).
 */
#ifndef PLUME_TACHES_H
#define PLUME_TACHES_H

#include <stdbool.h>
#include <sys/types.h>

#define HIST 60          /* secondes d'historique dans les graphiques */
#define MAX_PROC 4096
#define MAX_CPU 256
#define MAX_DISQUE 16
#define MAX_RESEAU 16

struct proc {
	pid_t pid, ppid;
	uid_t uid;
	char nom[64];               /* nom affiché (programme) */
	char cmd[512];              /* ligne de commande complète */
	char user[32];
	char etat;                  /* R S D Z T… */
	int threads;
	unsigned long long ticks;   /* temps CPU cumulé (utime + stime) */
	unsigned long long io;      /* octets lus + écrits (si lisible) */
	bool io_ok;
	double cpu;                 /* % de toute la machine, sur la dernière seconde */
	double disque;              /* octets/s */
	unsigned long mem;          /* mémoire privée, en Kio */
	pid_t chef;                 /* processus qui a la fenêtre (0 : arrière-plan) */
	bool fenetre;               /* ce processus a lui-même une fenêtre */
	char app[64];               /* nom de l'application (fichier .desktop), si fenêtre */
	bool vu;
};

struct disque {
	char nom[32], modele[96];
	unsigned long long lus, ecrits, actif_ms; /* secteurs, secteurs, ms d'activité (cumulés) */
	double lecture, ecriture;                 /* octets/s */
	double activite;                          /* % du temps occupé */
	double capacite;                          /* octets */
	double hist[HIST];
	bool vu;
};

struct reseau {
	char nom[32], ipv4[48];
	bool wifi;
	unsigned long long recus, envoyes;
	double reception, envoi;                  /* octets/s */
	double hist_r[HIST], hist_e[HIST];
	bool vu;
};

struct systeme {
	struct proc p[MAX_PROC];
	int np;
	/* processeur */
	char modele_cpu[128];
	int ncpu, coeurs;
	double cpu, ghz;
	double coeur[MAX_CPU];
	double hist_cpu[HIST];
	unsigned long long cpu_total, cpu_idle;
	unsigned long long c_total[MAX_CPU], c_idle[MAX_CPU];
	int threads, nproc;
	double uptime;
	/* mémoire (Kio) */
	unsigned long mem_total, mem_dispo, mem_cache, swap_total, swap_libre;
	double hist_mem[HIST];
	/* disques, réseau */
	struct disque d[MAX_DISQUE];
	int nd;
	struct reseau r[MAX_RESEAU];
	int nr;
	double dt;                                /* secondes depuis la mesure précédente */
	double t_prec;
	int tour;
};

void sys_init(struct systeme *s);
void sys_mesurer(struct systeme *s);
/* fenêtres ouvertes (pid → application), relu toutes les 2 secondes via swaymsg */
void sys_fenetres(struct systeme *s);
struct proc *sys_proc(struct systeme *s, pid_t pid);
void format_octets(double o, char *buf, int cap);  /* « 12,4 Mo » */
void format_debit(double o, char *buf, int cap);   /* « 1,2 Mo/s » */
void format_duree(double sec, char *buf, int cap); /* « 2:04:13:05 » (j:h:min:s) */

#endif
