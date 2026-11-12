// Chunk compressions (§6 M9 V3): none, lz4 and zstd; fw records with zstd, lz4 is for files other tools wrote
import lz4 from "@foxglove/wasm-lz4";
import * as zstd from "@foxglove/wasm-zstd";

let loaded = false;

// The wasm decoders load asynchronously: await this once before reading a file
export async function decompressReady(): Promise<void> {
  if (loaded) return;
  await Promise.all([zstd.isLoaded, lz4.isLoaded]);
  loaded = true;
}

export function decompress(compression: string, data: Uint8Array, size: number): Uint8Array {
  if (compression === "") return data;
  if (!loaded) throw new Error("decompressReady() was not awaited");
  if (compression === "zstd") return zstd.decompress(data, size);
  if (compression === "lz4") return lz4(data, size);
  throw new Error(`chunk compression '${compression}' is not supported (only none, lz4 and zstd)`);
}
