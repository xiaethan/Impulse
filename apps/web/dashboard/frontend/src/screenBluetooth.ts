const LINK_SERVICE = "9b3c1a40-7e2d-4b8f-9a11-6d5e4c3b2a10";
const LINK_PROVISION = "9b3c1a40-7e2d-4b8f-9a11-6d5e4c3b2a11";
const LINK_STATUS = "9b3c1a40-7e2d-4b8f-9a11-6d5e4c3b2a12";

type LinkStage = "ready" | "joining" | "socket" | "failed" | "oarlock";

type BluetoothCharacteristic = {
  value: DataView | null;
  writeValue(value: BufferSource): Promise<void>;
  startNotifications(): Promise<BluetoothCharacteristic>;
  addEventListener(type: "characteristicvaluechanged", listener: () => void): void;
};

type BluetoothService = {
  getCharacteristic(uuid: string): Promise<BluetoothCharacteristic>;
};

type BluetoothDevice = {
  name?: string;
  gatt?: {
    connect(): Promise<{ getPrimaryService(uuid: string): Promise<BluetoothService> }>;
  };
};

type BluetoothPort = {
  requestDevice(options: {
    filters: Array<{ namePrefix: string }>;
    optionalServices: string[];
  }): Promise<BluetoothDevice>;
};

function bluetoothPort(): BluetoothPort | null {
  const candidate = navigator as Navigator & { bluetooth?: BluetoothPort };
  return candidate.bluetooth ?? null;
}

export type ScreenLink = {
  name: string;
  write(input: { ssid: string; password: string; url: string }, onStage: (stage: LinkStage) => void): Promise<void>;
};

export function bluetoothAvailable(): boolean {
  return bluetoothPort() !== null;
}

export async function pickScreen(): Promise<ScreenLink> {
  const bluetooth = bluetoothPort();
  if (!bluetooth) {
    throw new Error("This browser cannot use Bluetooth. Open the dashboard in Chrome.");
  }
  const device = await bluetooth.requestDevice({
    filters: [{ namePrefix: "Impulse-" }],
    optionalServices: [LINK_SERVICE],
  });
  const server = await device.gatt?.connect();
  if (!server) {
    throw new Error("The screen did not open a connection.");
  }
  const service = await server.getPrimaryService(LINK_SERVICE);
  const status = await service.getCharacteristic(LINK_STATUS);
  const provision = await service.getCharacteristic(LINK_PROVISION);
  const name = device.name?.startsWith("Impulse-") ? device.name.slice("Impulse-".length) : "";
  return {
    name,
    async write(input, onStage) {
      await status.startNotifications();
      status.addEventListener("characteristicvaluechanged", () => {
        const view = status.value;
        if (!view) {
          return;
        }
        try {
          const body = JSON.parse(new TextDecoder().decode(view)) as { stage?: LinkStage };
          if (body.stage) {
            onStage(body.stage);
          }
        } catch {
          /* The screen sends short JSON status notes. Ignore a partial one. */
        }
      });
      const payload = JSON.stringify({ ssid: input.ssid, password: input.password, url: input.url });
      await provision.writeValue(new TextEncoder().encode(payload));
    },
  };
}
