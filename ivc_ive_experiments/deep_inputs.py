"""Download a resumable, exact prefix of the official DEEP1B binary."""
from concurrent.futures import ThreadPoolExecutor, as_completed
import argparse
import json
import os
from pathlib import Path
import struct
import time
from urllib.request import Request, urlopen

from prepare_inputs import digest,save

SOURCE = 'https://storage.yandexcloud.net/yandex-research/ann-datasets/DEEP/'
BASE_BYTES = 384_000_000_008
ROW_BYTES = 96*4
PART_BYTES = 64*1024**2
NODES = 180_000_000
QUERY_BYTES = 8+10_000*ROW_BYTES


def request_span(url, start, stop, total, etag=None):
    headers={'Range':f'bytes={start}-{stop-1}','Accept-Encoding':'identity'}
    if etag:
        headers['If-Match']=etag
    request = Request(url, headers=headers)
    response = urlopen(request, timeout=30)
    if response.status!=206 or response.headers.get('Content-Range')!=f'bytes {start}-{stop-1}/{total}':
        response.close()
        raise IOError(f'official server did not accept byte span {start}:{stop} of {total}')
    if etag and response.headers.get('ETag')!=etag:
        response.close()
        raise IOError('official DEEP1B source changed between byte spans')
    return response


def fetch_span(url, fd, start, stop, total, etag=None):
    error = None
    for attempt in range(5):
        try:
            with request_span(url,start,stop,total,etag) as stream:
                cursor=start
                while cursor<stop:
                    block=stream.read(min(1024**2,stop-cursor))
                    if not block or os.pwrite(fd,block,cursor)!=len(block):
                        raise IOError(f'short disk or download write at {cursor}')
                    cursor+=len(block)
                if stream.read(1):
                    raise IOError('response contained data past the requested range')
            return
        except (OSError, TimeoutError) as exc:
            error=exc
            time.sleep(attempt+1)
    raise OSError(f'download failed for exact bytes {start}-{stop-1}') from error


def write_progress(path, progress):
    temp=path.with_suffix('.tmp')
    save(temp,progress)
    temp.replace(path)


def download(folder, nodes):
    folder.mkdir(parents=True,exist_ok=True)
    url=SOURCE+'base.1B.fbin'
    with request_span(url,0,8,BASE_BYTES) as header:
        etag=header.headers.get('ETag')
        if header.read() != struct.pack('<II',1_000_000_000,96):
            raise ValueError('unexpected official DEEP1B source header')
    destination=folder/f'base.{nodes//1_000_000}M.fbin'
    progress_file=folder/'download-progress.json'
    size=8+nodes*ROW_BYTES
    if not destination.exists():
        part=destination.with_suffix('.partial')
        progress=json.loads(progress_file.read_text()) if progress_file.is_file() else {'bytes':size,'etag':etag,'finished':[]}
        if (progress['bytes']!=size or progress['etag']!=etag
            or (progress['finished'] and (not part.exists() or part.stat().st_size!=size))):
            raise ValueError('saved download progress does not describe this DEEP prefix')
        with part.open('r+b' if part.exists() else 'w+b') as stream:
            fd=stream.fileno()
            if os.fstat(fd).st_size!=size:
                os.posix_fallocate(fd,0,size)
            spans=[(start,min(size,start+PART_BYTES)) for start in range(8,size,PART_BYTES)]
            if not set(progress['finished']).issubset(range(len(spans))):
                raise ValueError('invalid DEEP segment checkpoint')
            written=set(progress['finished'])
            with ThreadPoolExecutor(max_workers=4) as pool:
                pending={pool.submit(fetch_span,url,fd,start,stop,BASE_BYTES,etag):idx
                         for idx,(start,stop) in enumerate(spans) if idx not in written}
                try:
                    for f in as_completed(pending):
                        f.result()
                        written.add(pending[f])
                        if len(written)%16==0 or len(written)==len(spans):
                            os.fdatasync(fd)
                            progress['finished']=sorted(written)
                            write_progress(progress_file,progress)
                            print(f'DEEP base spans {len(written)}/{len(spans)}',flush=True)
                except BaseException:
                    for future in pending:
                        future.cancel()
                    raise
            if len(written)!=len(spans):
                raise ValueError('some DEEP spans were not received')
            if os.pwrite(fd,struct.pack('<II',nodes,96),0)!=8:
                raise OSError('could not write local DEEP subset header')
            os.fdatasync(fd)
        part.replace(destination)
    query=folder/'query.public.10K.fbin'
    if not query.exists():
        partial=query.with_suffix('.partial')
        with partial.open('wb') as stream:
            fetch_span(SOURCE+query.name,stream.fileno(),0,QUERY_BYTES,QUERY_BYTES)
            os.fdatasync(stream.fileno())
        partial.replace(query)
    for path,data in ((destination,(nodes,96,size)),(query,(10_000,96,QUERY_BYTES))):
        with path.open('rb') as stream:
            if struct.unpack('<II',stream.read(8))!=data[:2] or path.stat().st_size!=data[2]:
                raise ValueError(f'invalid DEEP input {path}')
    save(folder/'source.json',{'base_url':url,'base_source_payload_range':[8,size-1],
        'source_rows':'original DEEP1B rows 0 through 179999999, retained order',
        'source_etag':etag,'query_url':SOURCE+query.name,
        'base_sha256':digest(destination),'query_sha256':digest(query)})
    return destination,query


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folder',type=Path)
    args=parser.parse_args()
    download(args.folder,NODES)
