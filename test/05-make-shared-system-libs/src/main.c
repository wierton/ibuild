#include "core.h"

#include <dlfcn.h>
#include <stdio.h>

typedef double (*plugin_score_fn)(double);

int main(void) {
	void *handle = dlopen("libplugin.so", RTLD_NOW);
	if (!handle) {
		puts(dlerror());
		return 1;
	}
	plugin_score_fn plugin_score = (plugin_score_fn)dlsym(handle, "plugin_score");
	if (!plugin_score) {
		puts(dlerror());
		return 1;
	}
	printf("%.2f %.2f\n", core_score(9.0), plugin_score(9.0));
	dlclose(handle);
	return 0;
}
