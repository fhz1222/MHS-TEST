from __future__ import annotations

import json
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / "apps/operations-ui"
CANONICAL_UI_MAP = ROOT / "examples/maps/compiled/mvp-simple/ui-map.json"


def require(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(message)


def require_unique(items: list[dict[str, object]], field: str, label: str) -> None:
    values = [str(item.get(field, "")) for item in items]
    require(all(values), f"canonical UI map has an empty {label} identity")
    require(len(values) == len(set(values)), f"canonical UI map has duplicate {label}")


def check_canonical_ui_map() -> None:
    ui_map = json.loads(CANONICAL_UI_MAP.read_text(encoding="utf-8"))
    require(ui_map.get("schemaVersion") == "mhs.ui-map/v1", "wrong UI map schema")
    require(ui_map.get("compilerVersion") == "mhs-map-compiler/0.2.0", "wrong UI map compiler")
    require(ui_map.get("site", {}).get("code") == "SITE_DEMO", "wrong UI map Site")
    require(ui_map.get("mapVersion") == "0.1.0", "wrong UI map version")
    source_sha = str(ui_map.get("sourceSha256", ""))
    require(
        len(source_sha) == 64
        and all(character in "0123456789abcdef" for character in source_sha),
        "wrong UI map source SHA",
    )

    floors = ui_map.get("floors", [])
    waypoints = ui_map.get("waypoints", [])
    source_lanes = ui_map.get("sourceLanes", [])
    directed_lanes = ui_map.get("directedLanes", [])
    locations = ui_map.get("locations", [])
    require(
        tuple(map(len, (floors, waypoints, source_lanes, directed_lanes, locations)))
        == (2, 6, 5, 10, 3),
        "canonical UI map counts drifted from 2/6/5/10/3",
    )
    require_unique(floors, "code", "floor")
    require_unique(waypoints, "code", "waypoint")
    require_unique(source_lanes, "vdaEdgeId", "source lane")
    require_unique(directed_lanes, "edgeId", "directed lane")
    require_unique(locations, "code", "location")

    floor_codes = {str(floor["code"]) for floor in floors}
    waypoint_floor = {
        str(waypoint["code"]): str(waypoint["floorCode"])
        for waypoint in waypoints
    }
    require(
        set(waypoint_floor.values()) <= floor_codes,
        "canonical UI map has a dangling waypoint floor",
    )
    for lane in [*source_lanes, *directed_lanes]:
        require(
            lane.get("from") in waypoint_floor and lane.get("to") in waypoint_floor,
            "canonical UI map has a dangling lane endpoint",
        )
    for location in locations:
        require(
            location.get("waypointCode") in waypoint_floor,
            "canonical UI map has a dangling location waypoint",
        )

    expected_floor_counts = {"F1": (4, 3, 2), "F2": (2, 1, 1)}
    for floor_code, expected in expected_floor_counts.items():
        actual = (
            sum(floor == floor_code for floor in waypoint_floor.values()),
            sum(
                waypoint_floor[str(lane["from"])] == floor_code
                and waypoint_floor[str(lane["to"])] == floor_code
                for lane in source_lanes
            ),
            sum(
                waypoint_floor[str(location["waypointCode"])] == floor_code
                for location in locations
            ),
        )
        require(actual == expected, f"canonical {floor_code} scene counts are {actual}")

    cross_floor_lanes = [
        lane
        for lane in source_lanes
        if waypoint_floor[str(lane["from"])] != waypoint_floor[str(lane["to"])]
    ]
    require(
        len(cross_floor_lanes) == 1 and cross_floor_lanes[0].get("type") == "LIFT",
        "canonical lift portal topology drifted",
    )


def main() -> None:
    required = [
        "package.json",
        "tsconfig.json",
        "vite.config.ts",
        "index.html",
        "src/main.tsx",
        "src/App.tsx",
        "src/styles.css",
        "src/api/client.ts",
        "src/api/types.ts",
        "src/api/useOperationsData.ts",
        "src/map/types.ts",
        "src/map/parseUiMap.ts",
        "src/map/loadUiMap.ts",
        "src/map/loadUiMap.test.ts",
        "src/map/useUiMap.ts",
        "src/map/buildMapScene.ts",
        "src/map/buildMapScene.test.ts",
        "src/map/draftTypes.ts",
        "src/map/mapTopology.ts",
        "src/map/sha256.ts",
        "src/map/validateMapDraft.ts",
        "src/map/validateMapDraft.test.ts",
        "src/map/persistMapDraft.ts",
        "src/map/persistMapDraft.test.ts",
        "src/map/mapCandidateReview.ts",
        "src/map/mapCandidateReview.test.ts",
        "src/map/useMapCandidateReview.ts",
        "src/map/mapDraftState.ts",
        "src/map/mapDraftState.test.ts",
        "src/map/useMapDraft.ts",
        "src/map/buildDraftPreview.ts",
        "src/map/buildDraftPreview.test.ts",
        "src/components/MapStudioCanvas.tsx",
        "src/components/MapSelectionPanel.tsx",
        "src/components/MapTopologyBrowser.tsx",
        "src/components/MapDraftIssues.tsx",
        "src/components/MapDraftWorkbench.tsx",
        "src/components/MapCandidateReview.tsx",
        "src/pages/OperationsDesk.tsx",
        "src/pages/MapStudio.tsx",
    ]
    missing = [path for path in required if not (APP / path).exists()]
    if missing:
        raise SystemExit(f"missing frontend files: {', '.join(missing)}")

    package = json.loads((APP / "package.json").read_text(encoding="utf-8"))
    tsconfig = json.loads((APP / "tsconfig.json").read_text(encoding="utf-8"))
    require(
        "src/**/*.test.ts" in tsconfig.get("exclude", []),
        "production TypeScript build must exclude Node-backed Vitest fixtures",
    )
    deps = {
        **package.get("dependencies", {}),
        **package.get("devDependencies", {}),
    }
    for dependency in [
        "react",
        "react-dom",
        "vite",
        "typescript",
        "lucide-react",
        "vitest",
    ]:
        if dependency not in deps:
            raise SystemExit(f"missing frontend dependency: {dependency}")
    require(package.get("scripts", {}).get("test") == "vitest run", "missing deterministic frontend test script")

    app_source = "\n".join(
        (APP / path).read_text(encoding="utf-8")
        for path in ["src/App.tsx", "src/pages/OperationsDesk.tsx", "src/pages/MapStudio.tsx"]
    )
    require("useOperationsData" in app_source, "Operations UI is not wired to the Kernel API data hook")
    require("MapStudio" in app_source, "Operations UI has no Map Studio navigation")

    component_sources = "\n".join(
        path.read_text(encoding="utf-8")
        for path in (APP / "src/components").glob("*.tsx")
    )
    if "api/mockData" in component_sources:
        raise SystemExit("Operations UI components still import mock data")

    map_sources = "\n".join(
        path.read_text(encoding="utf-8")
        for path in (APP / "src/map").glob("*.ts")
    )
    map_canvas = (APP / "src/components/MapStudioCanvas.tsx").read_text(
        encoding="utf-8"
    )
    topology_browser = (
        APP / "src/components/MapTopologyBrowser.tsx"
    ).read_text(encoding="utf-8")
    map_page = (APP / "src/pages/MapStudio.tsx").read_text(encoding="utf-8")
    draft_api = (APP / "src/map/validateMapDraft.ts").read_text(encoding="utf-8")
    persistence_api = (APP / "src/map/persistMapDraft.ts").read_text(
        encoding="utf-8"
    )
    persistence_test = (APP / "src/map/persistMapDraft.test.ts").read_text(
        encoding="utf-8"
    )
    candidate_api = (APP / "src/map/mapCandidateReview.ts").read_text(
        encoding="utf-8"
    )
    candidate_test = (APP / "src/map/mapCandidateReview.test.ts").read_text(
        encoding="utf-8"
    )
    candidate_hook = (APP / "src/map/useMapCandidateReview.ts").read_text(
        encoding="utf-8"
    )
    candidate_review = (
        APP / "src/components/MapCandidateReview.tsx"
    ).read_text(encoding="utf-8")
    draft_hook = (APP / "src/map/useMapDraft.ts").read_text(encoding="utf-8")
    draft_state = (APP / "src/map/mapDraftState.ts").read_text(encoding="utf-8")
    draft_preview = (APP / "src/map/buildDraftPreview.ts").read_text(
        encoding="utf-8"
    )
    map_topology = (APP / "src/map/mapTopology.ts").read_text(encoding="utf-8")
    sha256_source = (APP / "src/map/sha256.ts").read_text(encoding="utf-8")
    draft_workbench = (
        APP / "src/components/MapDraftWorkbench.tsx"
    ).read_text(encoding="utf-8")
    draft_issues = (
        APP / "src/components/MapDraftIssues.tsx"
    ).read_text(encoding="utf-8")
    structured_parser = (
        APP / "src/map/parseStructuredMap.ts"
    ).read_text(encoding="utf-8")
    structured_serializer = (
        APP / "src/map/serializeStructuredMap.ts"
    ).read_text(encoding="utf-8")
    structured_edits = (
        APP / "src/map/structuredMapEdits.ts"
    ).read_text(encoding="utf-8")
    structured_canvas = (
        APP / "src/components/MapStructuredCanvas.tsx"
    ).read_text(encoding="utf-8")
    structured_editor = (
        APP / "src/components/MapStructuredEditor.tsx"
    ).read_text(encoding="utf-8")
    vite_config = (APP / "vite.config.ts").read_text(encoding="utf-8")
    for marker in [
        "mhs.ui-map/v1",
        "/api/v1/maps/current/ui-map",
        "manifestSha256",
        "activationGeneration",
        "assertRuntimeMatchesMap",
        'cache: "no-store"',
        "sourceLanes",
        "waypointCode",
        "buildMapScene",
        "createMapViewport",
    ]:
        require(marker in map_sources, f"Map Studio source missing boundary marker: {marker}")
    require("buildMapScene" in map_canvas, "Map Studio canvas bypasses its tested floor scene")
    require("topology.floors.map" in topology_browser, "Map Studio floor selector is not topology-driven")
    require("MapTopologyBrowser" in map_page, "Map Studio does not share its topology browser")
    require("<MapDraftWorkbench" in map_page, "Map Studio has no isolated draft mode")
    require("<MapDraftWorkbench map=" not in map_page, "draft mode derives source from the ACTIVE read model")
    require('"active" | "draft"' in map_page, "Map Studio does not separate ACTIVE and draft modes")
    for marker in [
        "/api/v1/maps/validate",
        'method: "POST"',
        '"Content-Type": "application/json"',
        "body: sourceText",
        "canonicalSource",
        "sourceSha256",
        "WARNING",
        "ERROR",
        "MAX_MAP_SOURCE_BYTES",
    ]:
        require(marker in map_sources, f"Map draft source missing boundary marker: {marker}")
    for marker in [
        "action.revision !== state.revision",
        "action.revision !== state.requestRevision",
        'type: "edit"',
        "validation: null",
        "preview: null",
    ]:
        require(marker in draft_state, f"Map draft revision fence missing marker: {marker}")
    require("JSON.parse(canonicalSource)" in draft_preview, "draft preview is not built from authoritative canonical source")
    require("mhs.map/v1" in draft_preview, "draft preview lost the source schema fence")
    require("mhs.ui-map/v1" not in draft_preview, "draft preview impersonates a compiler UI artifact")
    for marker in [
        'sourceKind: "SOURCE_DRAFT"',
        'coordinateFrame: "FLOOR_SOURCE"',
        'sourceKind: "ACTIVE_UI_MAP"',
        'coordinateFrame: "COMPILER_PROJECTED"',
        "projectedPosition?: never",
    ]:
        require(marker in map_topology, f"Map topology source/draft fence missing marker: {marker}")
    for marker in ["subtle.digest", "sha256BytesHex", "new TextEncoder()"]:
        require(marker in sha256_source, f"Map draft SHA-256 fallback missing marker: {marker}")
    for marker in [
        "file.arrayBuffer()",
        "fileReadGeneration",
        "decodeMapSourceBytes",
        "downloadCanonicalSource",
        "new Blob([canonicalSource]",
        "validatedForExport",
        "SOURCE DRAFT",
        "不持久化、不发布、不激活",
        "key={state.structured.entryRevision}",
        "onIssueSelect",
    ]:
        require(marker in draft_workbench, f"Map draft workbench missing boundary marker: {marker}")
    require(
        draft_workbench.count("cancelPendingFileRead();") >= 4,
        "structured edits are not fenced against an in-flight file import",
    )
    require('state.phase === "validating"' in draft_issues, "draft validation has no in-progress status")
    require("parseMapValidationEnvelope" in draft_api, "draft API skips its strict response envelope")
    require("JSON.stringify" not in draft_api, "draft API reserializes source and can hide duplicate JSON keys")
    for marker in [
        'export const MAP_VERSIONS_URL = "/api/v1/maps/versions"',
        'method: "POST"',
        '"X-Map-Source-Sha256": expectedSha',
        "body: canonicalSource",
        "sha256Utf8Hex(canonicalSource)",
        'method: "GET"',
        "expectedSourceUrl",
        "source.sourceSha256",
        "source.canonicalSource",
        "HTTP status 与 idempotentReplay",
        "compilePersistedMapDraft",
        "expectedCompileUrl",
        '"X-Map-Source-Sha256": expectedSha',
        "compilerVersion: nullableNonEmptyString",
        "manifestSha256: nullableSourceSha256",
        'cache: "no-store"',
    ]:
        require(
            marker in persistence_api,
            f"persisted draft API missing identity/boundary marker: {marker}",
        )
    require(
        "JSON.stringify" not in persistence_api,
        "persisted draft API reserializes canonical source bytes",
    )
    for marker in [
        'type: "save-started"',
        'type: "save-completed"',
        "action.currentRevision !== action.revision",
        'type: "catalog-completed"',
        "action.requestId !== state.catalogRequestId",
        'type: "reopen-completed"',
        "action.currentRevision !== action.startRevision",
        'type: "compile-started"',
        'type: "compile-completed"',
        "state.compileTarget?.mapVersionId",
    ]:
        require(
            marker in persistence_api,
            f"persisted draft request revision fence missing marker: {marker}",
        )
    for marker in [
        "persistMapDraft(",
        "listPersistedMapDrafts(",
        "loadPersistedMapDraftSource(",
        "compilePersistedMapDraft(",
        'type: "persisted-load"',
        'type: "persisted-saved"',
        "stateRef.current.revision",
    ]:
        require(
            marker in draft_hook,
            f"Map Studio save/catalog/reopen wiring missing marker: {marker}",
        )
    for marker in [
        "Save DRAFT",
        "Persisted map catalog",
        "Reopen",
        "Compile → VALIDATED",
        "persisted snapshot",
        "不会 publish 或 activate",
        "legacy / unnamed map",
    ]:
        require(
            marker in draft_workbench,
            f"Map Studio persistence workbench missing marker: {marker}",
        )
    for marker in [
        "posts the exact canonical bytes",
        "browser-verified SHA",
        "verifies reopened canonical UTF-8 bytes",
        "status combinations that contradict the receipt",
        "binds a save receipt only to the unchanged workspace revision",
        "compiles the selected persisted snapshot without a request body",
        "updates only the compiled persisted lifecycle identity",
    ]:
        require(marker in persistence_test, f"persisted draft test missing marker: {marker}")
    for marker in [
        "openStructuredSession",
        "rebaseStructuredSession",
        'type: "structured-command"',
        'type: "structured-undo"',
        'type: "structured-redo"',
        "applyStructuredResult",
    ]:
        require(marker in draft_state, f"structured draft revision state missing marker: {marker}")
    for marker in [
        "readRawObject",
        "properties 包含重复字段",
        "StructuredNumber",
        "editorId",
    ]:
        require(marker in structured_parser, f"lossless structured parser missing marker: {marker}")
    for marker in [
        "workingSource",
        "properties.raw",
        "assertRawProperties",
        "pathIndex",
    ]:
        require(marker in structured_serializer, f"structured serializer missing marker: {marker}")
    require(
        "JSON.stringify" not in structured_serializer,
        "structured serializer reconstructs opaque properties through JSON.stringify",
    )
    for marker in [
        "STRUCTURED_HISTORY_LIMIT",
        "entrySourceText",
        'sourceSha256: ""',
        'validatedRevision: -1',
        'case "floor.delete"',
        'case "waypoint.delete"',
        'case "lane.update"',
        'case "location.delete"',
    ]:
        require(marker in structured_edits, f"structured edit model missing marker: {marker}")
    for marker in [
        "setPointerCapture",
        "roundStructuredCanvasCoordinate",
        "onConnectWaypoints",
        "scene.portals",
        "SERVER VALIDATED",
        "LOCAL SOURCE · UNVALIDATED",
    ]:
        require(marker in structured_canvas, f"Source-only structured canvas missing marker: {marker}")
    for marker in [
        "metadata.update",
        "floor.add",
        "waypoint.add",
        "lane.add",
        "location.add",
        "Entity navigator",
        "properties · Raw 模式编辑",
        "selectionForStructuredIssuePath",
        "skipNextCommit",
    ]:
        require(marker in structured_editor, f"structured editor missing CRUD marker: {marker}")
    draft_boundary_source = "\n".join(
        [
            draft_api,
            draft_state,
            draft_preview,
            draft_workbench,
            structured_parser,
            structured_serializer,
            structured_edits,
            structured_canvas,
            structured_editor,
        ]
    )
    for forbidden in [
        "/publish",
        "/activate",
        "/rollback",
        "localStorage",
        "indexedDB",
    ]:
        require(
            forbidden not in draft_boundary_source,
            f"local draft crossed its no-persistence boundary: {forbidden}",
        )
    production_map_sources = {
        path.relative_to(APP).as_posix(): path.read_text(encoding="utf-8")
        for path in (APP / "src/map").glob("*.ts")
        if not path.name.endswith(".test.ts")
    }
    version_api_owners = [
        path
        for path, source in production_map_sources.items()
        if "/api/v1/maps/versions" in source
    ]
    require(
        set(version_api_owners)
        == {"src/map/mapCandidateReview.ts", "src/map/persistMapDraft.ts"},
        "map versions API must be owned only by the persistence and candidate clients: "
        + ", ".join(version_api_owners),
    )
    persisted_boundary_source = "\n".join(
        [persistence_api, persistence_test, draft_hook, draft_workbench]
    )
    for forbidden in [
        "/publish",
        "/activate",
        "/rollback",
        "localStorage",
        "indexedDB",
    ]:
        require(
            forbidden not in persisted_boundary_source,
            f"persisted DRAFT crossed its lifecycle/storage boundary: {forbidden}",
        )
    for marker in [
        '"X-Map-Source-Sha256"',
        '"X-Map-Manifest-Sha256"',
        '"mhs.map-impact/v1"',
        "impactSha256",
        "expectedActive",
        "expectedPublished",
        'candidateUrl(candidate.mapVersionId, "publish")',
        "runtimeChanged",
        "changesTruncated",
        "loadMapCandidateReview",
        "publishMapCandidate",
        "exactRecord",
        "MAP_CANDIDATE_COMPILER_VERSION",
        "isCurrentPublishReview",
    ]:
        require(marker in candidate_api, f"candidate API missing review/publish marker: {marker}")
    for marker in [
        "reviewRequestGeneration",
        "publishRequestGeneration",
        "AbortController",
        "snapshot.key !== selectedKey",
        "candidateKey(candidateRef.current)",
        "MapCandidateReviewApiError",
        'setPublishPhase("failed")',
        'setPublishPhase("uncertain")',
        "refreshRef.current()",
    ]:
        require(marker in candidate_hook, f"candidate request fence missing marker: {marker}")
    for marker in [
        "Publish 不是 Activate",
        "ACTIVE pointer",
        "activation generation",
        "Review candidate",
        "Publish candidate",
        "不要盲目重试",
        "localDraftDirty",
    ]:
        require(
            marker in candidate_review or marker in draft_workbench,
            f"candidate review UI missing lifecycle marker: {marker}",
        )
    for marker in [
        "both artifact identity headers",
        "ACTIVE and PUBLISHED snapshots",
        'not.toContain("activate")',
    ]:
        require(marker in candidate_test, f"candidate contract test missing marker: {marker}")
    for forbidden in ["/activate", "/rollback", "localStorage", "indexedDB"]:
        require(
            forbidden not in "\n".join([candidate_api, candidate_hook, candidate_review]),
            f"candidate review crossed its publish-only boundary: {forbidden}",
        )
    require("VITE_MAP_API_PROXY_TARGET" in vite_config, "Vite has no independent map API proxy")
    require("http://localhost:8084" in vite_config, "Vite map API default is not amr_map_service")
    require(
        "VITE_MAP_AUTHORING_API_PROXY_TARGET" in vite_config,
        "Vite has no independent map authoring API proxy",
    )
    require(
        "http://localhost:8085" in vite_config,
        "Vite authoring API default is not amr_map_authoring_service",
    )
    require(
        vite_config.index('"/api/v1/maps/versions"')
        < vite_config.index('"/api/v1/maps"'),
        "Vite authoring proxy must precede the read-only map proxy",
    )
    require(
        vite_config.index('"/api/v1/maps"') < vite_config.index('"/api"'),
        "Vite map proxy must precede the general API proxy",
    )

    all_frontend_source = "\n".join(
        path.read_text(encoding="utf-8")
        for path in (APP / "src").rglob("*")
        if path.suffix in {".ts", ".tsx", ".css"}
    )
    for forbidden in ["lane--main", "location--pickup", "location--dropoff"]:
        require(forbidden not in all_frontend_source, f"hard-coded map marker remains: {forbidden}")

    check_canonical_ui_map()
    print("frontend Operations Desk and Map Studio source ok")


if __name__ == "__main__":
    main()
