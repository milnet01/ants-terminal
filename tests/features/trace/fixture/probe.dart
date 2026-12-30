import 'dart:math';

int shipThreeBatchFive(int value) {
  return value + 1;
}

class BatchFiveBox {
  final int size = 1;
  int measure() {
    return shipThreeBatchFive(size);
  }
}

void batchFiveCaller() {
  final box = BatchFiveBox();
  box.measure();
  print(shipThreeBatchFive(2));
}
