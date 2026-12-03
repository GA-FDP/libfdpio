# Pelican protocol notes (recorded 2026-12-03, from omega06)

What libfdpio v3 relies on, observed against the live OSDF director and the
fdp-d3d origin. Tokens removed; job ids and dates are as recorded.

## Answers

- **Federation discovery:** `https://osg-htc.org/.well-known/pelican-configuration`
  gives `"director_endpoint": "https://osdf-director.osg-htc.org"`.
- **Director answers HEAD** (and GET) for `/api/v1.0/director/origin{path}` with
  `307`, `Location` and `Link`. HEAD is not 405, so Task 6 can use HEAD.
- **`Link` value** (file):
  `<https://fdp-d3d-origin.nationalresearchplatform.org:8443/fdp-d3d/archives/ptdata/ptdata3/16592x/165920.MAG>; rel="duplicate"; pri=1; depth=5`.
  `depth` is the number of path components below the namespace (`/fdp-d3d`):
  5 for `archives/ptdata/ptdata3/16592x/165920.MAG`, 3 for `archives/index/json`
  and for `no/such/thing`. Removing `depth` trailing components from the `Link`
  URL gives the origin prefix `https://fdp-d3d-origin.nationalresearchplatform.org:8443/fdp-d3d`.
- **No `X-Pelican-Broker` header.** The origin is reached directly from omega06;
  no connection broker is needed. The gate passes.
- **Directory:** the director drops the trailing slash: `/fdp-d3d/archives/index/json/`
  redirects to `.../fdp-d3d/archives/index/json` (`depth=3`). PROPFIND depth 1 on
  the slashless URL works (207, self entry href `/fdp-d3d/archives/index/json`, no
  trailing slash); with the slash the self href keeps it.
- **Missing path under a known namespace** is still redirected (307, `depth=3`);
  the origin then answers 404.
- **Unknown namespace:** the director answers 404 itself (JSON body).
- **Range GET:** `206 Partial Content`, exact `Content-Length: 64`,
  `Content-Range: bytes 0-63/323076096`. The origin speaks HTTP/1.1
  (`Server: XrootD/v5.9.2`); the director HTTP/2 (`server: pelican/26.0.0`).
- **HEAD on origin:** `200`, `Content-Length: 323076096`, `Accept-Ranges: bytes`
  (no `Last-Modified` header).
- **Token sent to the director is echoed into `Location` as `?authz=<JWT>`.**
  libfdpio therefore never sends the token to the director (it needs none).
- **No token:** origin GET and PROPFIND both answer **403** (not 401).
- **Range wholly past EOF:** **416**.
- **GET and HEAD on a directory URL: 200**; HEAD reports a meaningless
  `Content-Length: 6`. `fdpio_open` (HEAD) therefore succeeds on a directory with
  size 6; v3 accepts this rather than add a PROPFIND to every open, since no
  caller opens directories. `fdpio_stat` (PROPFIND) reports directories correctly.
- **PROPFIND multistatus:** root `D:multistatus` with `xmlns:D="DAV:"`; each
  `D:response` redeclares `xmlns:lp1="DAV:"`, and the properties use the `lp1:`
  prefix (`lp1:getcontentlength`, `lp1:getlastmodified`, `lp1:resourcetype`),
  plus non-standard `lp1:iscollection` (`0`/`1`, sometimes repeated) and
  `lp1:executable`. Directories carry `<lp1:resourcetype><D:collection/></lp1:resourcetype>`.
  Parse by namespace URI or local name, never by prefix.
- **Hrefs** are absolute paths, not URLs. The `:` in
  `json_indexes_2026-06-23_15:20:51` is **not** percent-encoded.
- Directory entries carry a `getcontentlength` too (e.g. `783`); ignore it for
  directories.

## Raw headers

### Step 2: director, HEAD `/api/v1.0/director/origin/fdp-d3d/archives/ptdata/ptdata3/16592x/165920.MAG`

```
HTTP/2 307
access-control-allow-headers: Content-Type, Authorization, Depth
access-control-allow-methods: GET, PUT, OPTIONS, PROPFIND
access-control-allow-origin: *
access-control-expose-headers: Content-Type, Authorization, X-Pelican-User, X-Pelican-Timeout, X-Pelican-Token-Generation, X-Pelican-Authorization, X-Pelican-Namespace
content-type: text/html; charset=utf-8
link: <https://fdp-d3d-origin.nationalresearchplatform.org:8443/fdp-d3d/archives/ptdata/ptdata3/16592x/165920.MAG>; rel="duplicate"; pri=1; depth=5
location: https://fdp-d3d-origin.nationalresearchplatform.org:8443/fdp-d3d/archives/ptdata/ptdata3/16592x/165920.MAG
server: pelican/26.0.0
x-pelican-authorization: issuer=https://fdp-d3d-origin.nationalresearchplatform.org:8000/api/v1.0/issuer/ns/fdp-d3d
x-pelican-authorization: issuer=https://fdp-d3d-origin.nationalresearchplatform.org:8000
x-pelican-authorization: issuer=https://t.nationalresearchplatform.org/fdp
x-pelican-authorization: issuer=https://osg-htc.org/osdf/fdp
x-pelican-namespace: namespace=/fdp-d3d, require-token=true, collections-url=https://fdp-d3d-origin.nationalresearchplatform.org:8443
x-pelican-token-generation: issuer=https://fdp-d3d-origin.nationalresearchplatform.org:8000/api/v1.0/issuer/ns/fdp-d3d, max-scope-depth=3, strategy=OAuth2, base-path=/fdp-d3d
```
GET gives the same headers plus `content-length: 142`.

### Step 3: origin range GET `-r 0-63`

```
HTTP/1.1 206 Partial Content
Connection: Keep-Alive
Server: XrootD/v5.9.2
Access-Control-Allow-Origin: *
Access-Control-Allow-Headers: Authorization,Want-Digest,Content-Type,User-Agent
Content-Length: 64
Content-Range: bytes 0-63/323076096
```

### Step 4: PROPFIND depth 0 on the file

```xml
<?xml version="1.0" encoding="utf-8"?>
<D:multistatus xmlns:D="DAV:" xmlns:ns1="http://apache.org/dav/props/" xmlns:ns0="DAV:">
<D:response xmlns:lp1="DAV:" xmlns:lp2="http://apache.org/dav/props/" xmlns:lp3="LCGDM:">
<D:href>/fdp-d3d/archives/ptdata/ptdata3/16592x/165920.MAG</D:href>
<D:propstat>
<D:prop>
<lp1:getcontentlength>323076096</lp1:getcontentlength>
<lp1:getlastmodified>Wed, 02 Mar 2016 18:35:48 GMT</lp1:getlastmodified>
<lp1:resourcetype/>
<lp1:iscollection>0</lp1:iscollection>
<lp1:executable>F</lp1:executable>
</D:prop>
<D:status>HTTP/1.1 200 OK</D:status>
</D:propstat>
</D:response>
</D:multistatus>
```

### Step 4: PROPFIND depth 1 on `/fdp-d3d/archives/index/json/` (first two entries)

```xml
<D:response xmlns:lp1="DAV:" xmlns:lp2="http://apache.org/dav/props/" xmlns:lp3="LCGDM:">
<D:href>/fdp-d3d/archives/index/json/</D:href>
<D:propstat>
<D:prop>
<lp1:getcontentlength>6</lp1:getcontentlength>
<lp1:getlastmodified>Tue, 23 Jun 2026 23:36:30 GMT</lp1:getlastmodified>
<lp1:resourcetype><D:collection/></lp1:resourcetype>
<lp1:iscollection>1</lp1:iscollection>
<lp1:executable>T</lp1:executable>
<lp1:iscollection>1</lp1:iscollection>
</D:prop>
<D:status>HTTP/1.1 200 OK</D:status>
</D:propstat>
</D:response>
<D:response xmlns:lp1="DAV:" xmlns:lp2="http://apache.org/dav/props/" xmlns:lp3="LCGDM:">
<D:href>/fdp-d3d/archives/index/json/json_indexes_2026-06-23_15:20:51</D:href>
...
```

### Step 5: director, directory / missing / unknown namespace

```
HEAD .../director/origin/fdp-d3d/archives/index/json/
HTTP/2 307
link: <https://fdp-d3d-origin.nationalresearchplatform.org:8443/fdp-d3d/archives/index/json>; rel="duplicate"; pri=1; depth=3
location: https://fdp-d3d-origin.nationalresearchplatform.org:8443/fdp-d3d/archives/index/json

HEAD .../director/origin/fdp-d3d/no/such/thing
HTTP/2 307
link: <https://fdp-d3d-origin.nationalresearchplatform.org:8443/fdp-d3d/no/such/thing>; rel="duplicate"; pri=1; depth=3
location: https://fdp-d3d-origin.nationalresearchplatform.org:8443/fdp-d3d/no/such/thing
(origin HEAD on that location: 404)

HEAD .../director/origin/not-a-namespace/x
HTTP/2 404
content-type: application/json; charset=utf-8
server: pelican/26.0.0
content-length: 183
```
