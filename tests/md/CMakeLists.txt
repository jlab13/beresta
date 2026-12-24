brs_test(test_md test_md.c DEPS brs_md TIMEOUT 600)
brs_test(test_edit test_edit.c DEPS brs_md)
brs_test(test_html test_html.c DEPS brs_md)
brs_test(test_conceal test_conceal.c DEPS brs_md)
