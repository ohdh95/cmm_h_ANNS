# BIGANN360M Cylon+ 재측정

IV-C는 W=4, T=1, K=10의 각 검색 조건에서 원본 순서 10,000건을 사용했다.
IV-D는 같은 쿼리의 논리 페이지 트레이스를 재생했다. 원본 캐시 시뮬레이터를 확보하지 못해 전체 연관 모델과 논리 페이지 modulo 기반 16-way 모델을 기록했다.
IV-E는 다섯 순열마다 연속 패스의 지연과 200-query 경계에서 수집한 별도 카운터 패스를 사용했다. 두 패스의 읽기 총량과 검색 결과를 교차 검증했다. 레이아웃별 인덱스와 PQ는 순열 사이에 유지했다.

- IV-C L=300 starling latency reduction (%) 22.546 (기존 22.660)
- IV-C L=300 starling NAND reduction (%) 23.495 (기존 24.170)
- IV-C L=300 margo latency reduction (%) 22.419 (기존 22.600)
- IV-C L=300 margo NAND reduction (%) 23.453 (기존 23.530)
- IV-D diskann normalized unique pages 1.000 (기존 1.000)
- IV-D diskann one-touch pages (%) 91.555 (기존 91.570)
- IV-D diskann full associativity FIFO miss rate (%) 90.396 (기존 90.540)
- IV-D diskann full associativity LRU miss rate (%) 90.208 (기존 90.370)
- IV-E diskann mean_latency_ms_mean first/last reduction (%) 4.866 (기존 7.870)
- IV-E diskann demand_reads_per_query_mean first/last reduction (%) 7.664 (기존 7.670)
- IV-D starling normalized unique pages 0.776 (기존 0.769)
- IV-D starling one-touch pages (%) 76.093 (기존 75.440)
- IV-D starling full associativity FIFO miss rate (%) 69.144 (기존 68.650)
- IV-D starling full associativity LRU miss rate (%) 69.004 (기존 68.520)
- IV-E starling mean_latency_ms_mean first/last reduction (%) 5.447 (기존 9.340)
- IV-E starling demand_reads_per_query_mean first/last reduction (%) 8.401 (기존 8.780)
- IV-D margo normalized unique pages 0.775 (기존 0.775)
- IV-D margo one-touch pages (%) 75.366 (기존 75.290)
- IV-D margo full associativity FIFO miss rate (%) 69.177 (기존 69.230)
- IV-D margo full associativity LRU miss rate (%) 69.048 (기존 69.110)
- IV-E margo mean_latency_ms_mean first/last reduction (%) 5.818 (기존 9.040)
- IV-E margo demand_reads_per_query_mean first/last reduction (%) 8.810 (기존 8.690)
