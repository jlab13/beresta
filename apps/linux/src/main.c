#include "app/application.h"
#include "core/i18n.h"

int main(int argc, char **argv) {
	beresta_i18n_init();
	g_autoptr(BerestaApplication) app = beresta_application_new(argc, argv);
	return g_application_run(G_APPLICATION(app), argc, argv);
}
