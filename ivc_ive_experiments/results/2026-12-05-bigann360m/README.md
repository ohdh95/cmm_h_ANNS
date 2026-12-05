# BIGANN360M Cylon+ IV-C~IV-E

DiskANN, Starling, MARGO를 같은 Cylon+ 설정과 BIGANN360M 그래프로 비교했다. IV-C는 24조건, IV-D는 3개 레이아웃의 독립 트레이스, IV-E는 5개 쿼리 순서별 50구간을 모두 검증했다.

| L=300, W=4 | Recall@10 (%) | 평균 지연 (ms) | NAND 읽기/쿼리 |
| --- | ---: | ---: | ---: |
| diskann | 97.086 | 17.79 | 296.07 |
| starling | 97.086 | 13.78 | 226.51 |
| margo | 97.086 | 13.80 | 226.64 |

- [IV-C 검색 성능](ivc-summary.csv)
- [IV-D 캐시 재생](ivd-summary.csv)
- [IV-E 750구간](ive-window-stats.csv)과 [구간 평균 범위](ive-window-summary.csv)
- [PDF 그림](figures), [논문용 수치](paper-numbers.md), [기존 결과와 비교](old-vs-new.csv)
- [입력 해시](input_manifest.json), [실행별 바이너리와 원본 해시](provenance.json), [VM 복구 기록](vm-recovery-2026-12-05.txt)
- [원본 압축본과 SHA-256](https://github.com/ohdh95/cmm_h_ANNS/releases/tag/ivc-ive-bigann360m-2026-12-05)

IV-D는 완전 연관 및 논리 페이지 번호를 사용한 16-way 시뮬레이션이다. IV-E의 지연과 카운터는 동일한 순열을 사용한 별도 패스에서 확보했고, 읽기 총량 및 검색 결과가 일치했다. VM 재시작 전후 QEMU 해시, 커널, 장치 설정과 코어 배치를 확인했다.
