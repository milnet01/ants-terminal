import Foundation

func shipThreeBatchFive(_ value: Int) -> Int {
    return value + 1
}

struct BatchFiveBox {
    let size = 1
    func measure() -> Int {
        return shipThreeBatchFive(size)
    }
}

protocol BatchFiveShape {
    func area() -> Int
}

func batchFiveCaller() {
    let box = BatchFiveBox()
    _ = box.measure()
}
