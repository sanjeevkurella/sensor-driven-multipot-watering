/* Runs the soft-voting C classifier on a CSV of inputs (4 floats per line) and prints one class per line. */
#include <stdio.h>
#include "health_model_soft.h"
int main(int argc, char **argv) {
  FILE *f = fopen(argc > 1 ? argv[1] : "xte.csv", "r");
  if (!f) { perror("input"); return 1; }
  float x[4];
  while (fscanf(f, "%f,%f,%f,%f", &x[0], &x[1], &x[2], &x[3]) == 4) printf("%d\n", health_model_predict_soft(x, 0));
  fclose(f);
  return 0;
}
