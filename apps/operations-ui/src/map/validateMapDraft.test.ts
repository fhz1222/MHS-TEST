import { afterEach, describe, expect, it, vi } from "vitest";
import { createHash } from "node:crypto";
import {
  decodeMapSourceBytes,
  MAP_COMPILER_VERSION,
  MAX_MAP_SOURCE_BYTES,
  sourceByteLength
} from "./draftTypes";
import {
  parseMapValidationEnvelope,
  validateMapDraft
} from "./validateMapDraft";
import { sha256BytesHex, sha256Utf8Hex } from "./sha256";

function envelope(data: unknown) {
  return {
    success: true,
    data,
    error: null,
    requestId: "req-draft-test"
  };
}

function validData(canonicalSource = "{\"schemaVersion\":\"mhs.map/v1\"}") {
  return {
    valid: true,
    issues: [],
    canonicalSource,
    sourceSha256: createHash("sha256").update(canonicalSource).digest("hex"),
    compilerVersion: MAP_COMPILER_VERSION
  };
}

afterEach(() => {
  vi.unstubAllGlobals();
});

describe("map draft validation API", () => {
  it("matches SHA-256 known vectors in the dependency-free implementation", () => {
    const encode = (value: string) => new TextEncoder().encode(value);

    expect(sha256BytesHex(encode(""))).toBe(
      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
    );
    expect(sha256BytesHex(encode("abc"))).toBe(
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
    );
    expect(
      sha256BytesHex(
        encode("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")
      )
    ).toBe(
      "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"
    );
  });

  it("hashes exact UTF-8 bytes through the fallback when subtle is unavailable", async () => {
    vi.stubGlobal("crypto", {});

    await expect(sha256Utf8Hex("地图🗺️")).resolves.toBe(
      "c21764b0642f781d505fcd6d50b42d4f78ff69644dbc3ac2dd367e43041eb5a1"
    );
  });

  it("prefers WebCrypto and gives it the exact UTF-8 bytes", async () => {
    const expectedHex =
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    const digest = vi.fn().mockResolvedValue(
      Uint8Array.from(
        expectedHex.match(/../g) ?? [],
        (pair) => Number.parseInt(pair, 16)
      ).buffer
    );
    vi.stubGlobal("crypto", { subtle: { digest } });

    await expect(sha256Utf8Hex("abc")).resolves.toBe(expectedHex);
    expect(digest).toHaveBeenCalledWith(
      "SHA-256",
      Uint8Array.from([0x61, 0x62, 0x63])
    );
  });

  it("validates canonical identity without WebCrypto", async () => {
    const canonicalSource = '{"name":"地图🗺️"}';
    vi.stubGlobal("crypto", {});
    vi.stubGlobal("fetch", vi.fn().mockResolvedValue({
      ok: true,
      status: 200,
      json: async () => envelope(validData(canonicalSource))
    }));

    const result = await validateMapDraft(
      canonicalSource,
      new AbortController().signal
    );

    expect(result.canonicalSource).toBe(canonicalSource);
  });

  it("decodes imported files as strict UTF-8 without dropping a BOM", () => {
    const bytes = Uint8Array.from([0xef, 0xbb, 0xbf, 0x7b, 0x7d]);
    const decoded = decodeMapSourceBytes(bytes.buffer);

    expect(sourceByteLength(decoded)).toBe(bytes.byteLength);
    expect(decoded.codePointAt(0)).toBe(0xfeff);
    expect(() =>
      decodeMapSourceBytes(Uint8Array.from([0xc3, 0x28]).buffer)
    ).toThrow(/UTF-8/);
  });

  it("posts the exact source text without parsing or rewriting it", async () => {
    const source = '{"schemaVersion":"mhs.map/v1","duplicate":1,"duplicate":2}';
    const fetchMock = vi.fn().mockResolvedValue({
      ok: true,
      status: 200,
      json: async () => envelope(validData(source))
    });
    vi.stubGlobal("fetch", fetchMock);

    const result = await validateMapDraft(source, new AbortController().signal);

    expect(result.canonicalSource).toBe(source);
    expect(fetchMock).toHaveBeenCalledWith(
      "/api/v1/maps/validate",
      expect.objectContaining({
        method: "POST",
        body: source,
        headers: expect.objectContaining({ "Content-Type": "application/json" })
      })
    );
  });

  it("accepts an invalid compiler response with strict issues and no canonical source", async () => {
    vi.stubGlobal("fetch", vi.fn().mockResolvedValue({
      ok: true,
      status: 200,
      json: async () => envelope({
        valid: false,
        issues: [
          {
            code: "INVALID_JSON",
            path: "/",
            severity: "ERROR",
            message: "invalid JSON"
          }
        ],
        canonicalSource: null,
        sourceSha256: null,
        compilerVersion: MAP_COMPILER_VERSION
      })
    }));

    const result = await validateMapDraft("not json", new AbortController().signal);

    expect(result.valid).toBe(false);
    expect(result.issues[0]?.severity).toBe("ERROR");
  });

  it("accepts a valid compiler response that contains warnings", () => {
    const result = parseMapValidationEnvelope(
      envelope({
        ...validData(),
        issues: [
          {
            code: "LANE_LENGTH_MISMATCH",
            path: "/lanes/0/length",
            severity: "WARNING",
            message: "declared lane length differs from waypoint geometry"
          }
        ]
      })
    );

    expect(result.valid).toBe(true);
    expect(result.issues[0]?.severity).toBe("WARNING");
    expect(result.canonicalSource).not.toBeNull();
  });

  it("rejects a bare validation payload returned by fetch", async () => {
    vi.stubGlobal("fetch", vi.fn().mockResolvedValue({
      ok: true,
      status: 200,
      json: async () => validData()
    }));
    await expect(
      validateMapDraft("{}", new AbortController().signal)
    ).rejects.toThrow(/envelope/);
  });

  it("rejects a canonical source whose SHA-256 identity does not match", async () => {
    vi.stubGlobal("fetch", vi.fn().mockResolvedValue({
      ok: true,
      status: 200,
      json: async () =>
        envelope({
          ...validData(),
          sourceSha256: "a".repeat(64)
        })
    }));

    await expect(
      validateMapDraft("{}", new AbortController().signal)
    ).rejects.toThrow(/身份不一致/);
  });

  it("propagates network failures", async () => {
    vi.stubGlobal("fetch", vi.fn().mockRejectedValue(new TypeError("offline")));
    await expect(
      validateMapDraft("{}", new AbortController().signal)
    ).rejects.toThrow(/offline/);
  });

  it("rejects malformed issue severity", () => {
    expect(() =>
      parseMapValidationEnvelope(
        envelope({
          valid: false,
          issues: [{ code: "X", path: "/", severity: "WARN", message: "x" }],
          canonicalSource: null,
          sourceSha256: null,
          compilerVersion: MAP_COMPILER_VERSION
        })
      )
    ).toThrow(/WARNING.*ERROR/);
  });

  it("rejects an issue without a stable non-empty path", () => {
    expect(() =>
      parseMapValidationEnvelope(
        envelope({
          valid: false,
          issues: [{ code: "X", path: "", severity: "ERROR", message: "x" }],
          canonicalSource: null,
          sourceSha256: null,
          compilerVersion: MAP_COMPILER_VERSION
        })
      )
    ).toThrow(/path.*非空字符串/);
  });

  it("enforces the four MiB UTF-8 source limit before fetch", async () => {
    const fetchMock = vi.fn();
    vi.stubGlobal("fetch", fetchMock);
    expect(sourceByteLength("地图")).toBe(6);
    await expect(
      validateMapDraft(
        "x".repeat(MAX_MAP_SOURCE_BYTES + 1),
        new AbortController().signal
      )
    ).rejects.toThrow(/4 MiB/);
    expect(fetchMock).not.toHaveBeenCalled();
  });
});
