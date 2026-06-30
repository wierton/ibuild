#include <stdio.h>

static int value(void) {
	return 7;
}

int main(void) {
	printf("value=%d\n", value());
	return 0;
}
