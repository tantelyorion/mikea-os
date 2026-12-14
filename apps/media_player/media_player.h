#ifndef MIKEA_MEDIA_PLAYER_H
#define MIKEA_MEDIA_PLAYER_H

/* Fichier a lire : a appeler avant d'ouvrir ou de reveiller la fenetre. */
void media_player_set_file(const char* name);

/* Point d'entree du thread de la fenetre "Lecteur" (gui_window_open). */
void cmd_media_player(void);

#endif
