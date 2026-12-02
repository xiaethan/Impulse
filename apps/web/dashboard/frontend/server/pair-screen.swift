import CoreBluetooth
import Foundation

if CommandLine.arguments.count > 1 && CommandLine.arguments[1] == "watch" {
  final class Watcher: NSObject, CBCentralManagerDelegate {
    let serviceUUID = CBUUID(string: "9b3c1a40-7e2d-4b8f-9a11-6d5e4c3b2a10")
    var central: CBCentralManager!
    var reported: Set<String> = []

    override init() {
      super.init()
      central = CBCentralManager(delegate: self, queue: nil)
    }

    func centralManagerDidUpdateState(_ central: CBCentralManager) {
      if central.state == .poweredOn {
        central.scanForPeripherals(withServices: [serviceUUID], options: [CBCentralManagerScanOptionAllowDuplicatesKey: true])
        return
      }
      if central.state == .unauthorized || central.state == .poweredOff || central.state == .unsupported {
        exit(2)
      }
    }

    func centralManager(_ central: CBCentralManager, didDiscover peripheral: CBPeripheral, advertisementData: [String: Any], rssi RSSI: NSNumber) {
      let advertised = advertisementData[CBAdvertisementDataLocalNameKey] as? String ?? peripheral.name ?? ""
      let prefix = "Impulse-"
      guard advertised.hasPrefix(prefix), advertised.count == prefix.count + 8 else {
        return
      }
      let id = String(advertised.dropFirst(prefix.count))
      guard let maker = advertisementData[CBAdvertisementDataManufacturerDataKey] as? Data, maker.count >= 3, maker[2] == 1 else {
        return
      }
      if reported.insert(id).inserted {
        print(id)
        fflush(stdout)
      }
    }
  }

  let watcher = Watcher()
  DispatchQueue.main.asyncAfter(deadline: .now() + 2.2) {
    exit(0)
  }
  withExtendedLifetime(watcher) {
    RunLoop.main.run()
  }
}

if CommandLine.arguments.count > 2 && CommandLine.arguments[1] == "present" {
  let lookedFor = CommandLine.arguments[2]
  final class Finder: NSObject, CBCentralManagerDelegate {
    let wanted: String
    var central: CBCentralManager!

    init(wanted: String) {
      self.wanted = wanted
      super.init()
      central = CBCentralManager(delegate: self, queue: nil)
    }

    func centralManagerDidUpdateState(_ central: CBCentralManager) {
      if central.state == .poweredOn {
        central.scanForPeripherals(withServices: nil, options: [CBCentralManagerScanOptionAllowDuplicatesKey: true])
        return
      }
      if central.state == .unauthorized || central.state == .poweredOff || central.state == .unsupported {
        fputs("Bluetooth is off or this app is not allowed to use it.\n", stderr)
        exit(2)
      }
    }

    func pairingCode(_ data: Data) -> String? {
      let alphabet = Set("23456789ABCDEFGHJKLMNPQRSTUVWXYZ".utf8)
      let bytes = [UInt8](data)
      guard bytes.count >= 8 else {
        return nil
      }
      for start in 0...(bytes.count - 8) {
        let slice = bytes[start..<(start + 8)]
        if slice.allSatisfy({ alphabet.contains($0) }) {
          return String(bytes: slice, encoding: .utf8)
        }
      }
      return nil
    }

    func centralManager(_ central: CBCentralManager, didDiscover peripheral: CBPeripheral, advertisementData: [String: Any], rssi RSSI: NSNumber) {
      if let maker = advertisementData[CBAdvertisementDataManufacturerDataKey] as? Data,
         let code = pairingCode(maker),
         code.compare(wanted, options: .caseInsensitive) == .orderedSame {
        print(wanted)
        fflush(stdout)
        exit(0)
      }
      let advertised = advertisementData[CBAdvertisementDataLocalNameKey] as? String ?? peripheral.name ?? ""
      let impulse = "Impulse-\(wanted)"
      if advertised.compare(wanted, options: .caseInsensitive) == .orderedSame
        || advertised.compare(impulse, options: .caseInsensitive) == .orderedSame {
        print(wanted)
        fflush(stdout)
        exit(0)
      }
    }
  }

  let finder = Finder(wanted: lookedFor)
  DispatchQueue.main.asyncAfter(deadline: .now() + 3.5) {
    fputs("No oarlock named \(lookedFor) is nearby.\n", stderr)
    exit(7)
  }
  withExtendedLifetime(finder) {
    RunLoop.main.run()
  }
}

let screenId = CommandLine.arguments.count > 1 ? CommandLine.arguments[1] : ""
let payloadText = CommandLine.arguments.count > 2 ? CommandLine.arguments[2] : ""
let targetName = "Impulse-\(screenId)"
let serviceUUID = CBUUID(string: "9b3c1a40-7e2d-4b8f-9a11-6d5e4c3b2a10")
let provisionUUID = CBUUID(string: "9b3c1a40-7e2d-4b8f-9a11-6d5e4c3b2a11")

final class Pairer: NSObject, CBCentralManagerDelegate, CBPeripheralDelegate {
  let payload: Data
  var central: CBCentralManager!
  var peripheral: CBPeripheral?

  init(payload: Data) {
    self.payload = payload
    super.init()
    central = CBCentralManager(delegate: self, queue: nil)
  }

  func centralManagerDidUpdateState(_ central: CBCentralManager) {
    if central.state == .poweredOn {
      central.scanForPeripherals(withServices: [serviceUUID], options: [CBCentralManagerScanOptionAllowDuplicatesKey: false])
      return
    }
    if central.state == .unauthorized || central.state == .poweredOff || central.state == .unsupported {
      fputs("Bluetooth is off or this app is not allowed to use it.\n", stderr)
      exit(2)
    }
  }

  func centralManager(_ central: CBCentralManager, didDiscover peripheral: CBPeripheral, advertisementData: [String: Any], rssi RSSI: NSNumber) {
    let advertised = advertisementData[CBAdvertisementDataLocalNameKey] as? String ?? peripheral.name ?? ""
    if advertised != targetName {
      return
    }
    self.peripheral = peripheral
    central.stopScan()
    central.connect(peripheral, options: nil)
  }

  func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: Error?) {
    fputs("The screen did not accept the connection.\n", stderr)
    exit(3)
  }

  func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
    peripheral.delegate = self
    peripheral.discoverServices([serviceUUID])
  }

  func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
    guard let service = peripheral.services?.first(where: { $0.uuid == serviceUUID }) else {
      fputs("The screen has no pairing service.\n", stderr)
      exit(4)
    }
    peripheral.discoverCharacteristics([provisionUUID], for: service)
  }

  func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
    guard let characteristic = service.characteristics?.first(where: { $0.uuid == provisionUUID }) else {
      fputs("The screen has no pairing characteristic.\n", stderr)
      exit(5)
    }
    peripheral.writeValue(payload, for: characteristic, type: .withResponse)
  }

  func peripheral(_ peripheral: CBPeripheral, didWriteValueFor characteristic: CBCharacteristic, error: Error?) {
    if let error {
      fputs("\(error.localizedDescription)\n", stderr)
      exit(6)
    }
    exit(0)
  }
}

guard let payload = payloadText.data(using: .utf8), !screenId.isEmpty else {
  fputs("Missing screen id.\n", stderr)
  exit(1)
}

let pairer = Pairer(payload: payload)
DispatchQueue.main.asyncAfter(deadline: .now() + 8) {
  fputs("No screen named \(targetName) is nearby.\n", stderr)
  exit(7)
}
withExtendedLifetime(pairer) {
  RunLoop.main.run()
}
