# DEEP180M Cylon+ IV-C

공식 DEEP1B의 첫 1억 8천만 개 벡터로 DiskANN·Starling·MARGO 인덱스를 생성했다. 세 레이아웃이 같은 노드 레코드와 PQ를 사용함을 검증했다. 96차원 float32 벡터, 512바이트 노드 레코드, 페이지당 8개 레코드를 사용했다.

레이아웃마다 그래프와 PQ를 한 번 적재한다. 120쿼리 스모크를 통과한 뒤 각 L에 장치 캐시·EPT 초기화를 적용하고 10,000쿼리를 실행했다. W=4, K=10, T=1을 사용했다. 세 레이아웃의 24조건이 검증을 통과했다.

| L=300 | Recall@10 (%) | 평균 지연 (ms) | NAND 읽기/쿼리 |
| --- | ---: | ---: | ---: |
| diskann | 96.073 | 17.83 | 297.31 |
| starling | 96.073 | 14.44 | 237.90 |
| margo | 96.073 | 13.70 | 225.64 |

- [DEEP180M 24조건 CSV](ivc-summary.csv)와 [BIGANN360M·DEEP180M IV-C 48조건 CSV](ivc-summary-48-conditions.csv)
- [PDF 그림](figures), [논문용 수치](paper-numbers.md), [기존 수치와 비교](old-vs-new.csv)
- [입력 해시](input_manifest.json), [실행 환경](environment.json), [실행별 해시](provenance.json), [검증](verification.json)
- [원본 압축본과 SHA-256](https://github.com/ohdh95/cmm_h_ANNS/releases/tag/ivc-deep180m-2026-12-05)

생성 중 GT 출력 경로의 확장자를 바로잡고 기존 출력의 헤더, ID, 거리 순서와 표본 거리를 검증해 재사용했다. 그래프 생성 코드는 같은 실행 파일의 기존 빌드 기록에서 확인했고, 생성된 파일과 실제 사용한 실행 파일의 SHA-256을 함께 보존했다.
