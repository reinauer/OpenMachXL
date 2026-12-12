#include "espresso.h"
#include "signature.h"
#include <assert.h>
#include <limits.h>
#ifndef _WIN32
#include <sys/resource.h>
#endif

static FILE *input(const char *text)
{
    FILE *fp = tmpfile();
    assert(fp != NULL);
    assert(fputs(text, fp) >= 0);
    rewind(fp);
    return fp;
}

static void test_set_readers(void)
{
    static const char *invalid[] = {
        "", "-1 3\n", "1 -3\n", "1 2147483647\n",
        "2147483647 1\n", "1 1\n3ff 0\n", "1 33\n3 1\n"
    };
    size_t i;
    pset_family a, b;
    FILE *fp;
    for (i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        fp = input(invalid[i]);
        assert(sf_read(fp) == NULL);
        fclose(fp);
        fp = input(invalid[i]);
        assert(sf_bm_read(fp) == NULL);
        fclose(fp);
    }
    fp = input("2 3\n101\n010\n");
    a = sf_bm_read(fp);
    fclose(fp);
    assert(a != NULL && a->count == 2);
    b = sf_save(a);
    assert(sf_equal(a, b));
    set_insert(GETSET(b, 0), 1);
    assert(!sf_equal(a, b));
    sf_free(a);
    sf_free(b);
}

static void test_set_reader_row_limits(void)
{
    const int widths[] = {1, 33, ESPRESSO_MAX_SET_SIZE};
    pset_family (*readers[])(FILE *) = {sf_read, sf_bm_read};
    size_t width, reader;
    for (width = 0; width < sizeof widths / sizeof widths[0]; ++width) {
        const int cols = widths[width];
        const int limit = INT_MAX / SET_SIZE(cols) / (int)sizeof(espresso_word);
        for (reader = 0; reader < sizeof readers / sizeof readers[0]; ++reader) {
            FILE *fp = tmpfile();
            long body;
            assert(fp != NULL);
            assert(fprintf(fp, "%d %d\n", limit + 1, cols) > 0);
            body = ftell(fp);
            assert(body > 0);
            assert(fputs("0\n", fp) >= 0);
            rewind(fp);
            assert(readers[reader](fp) == NULL);
            /* Reject the declared size before inspecting or storing a row. */
            assert(ftell(fp) == body);
            fclose(fp);
        }
    }
}

static void test_matrix_readers(void)
{
    static const char *invalid[] = {
        "-1 0\n", "0 -1\n", "2147483647 0\n", "0 2147483647\n"
    };
    size_t i;
    sm_matrix *a;
    FILE *fp;
    for (i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        fp = input(invalid[i]);
        assert(!sm_read(fp, &a));
        sm_free(a);
        fclose(fp);
        fp = input(invalid[i]);
        assert(!sm_read_compressed(fp, &a));
        sm_free(a);
        fclose(fp);
    }
    fp = input("1 1\n0 2\n");
    assert(!sm_read_compressed(fp, &a));
    sm_free(a);
    fclose(fp);
    fp = input("1 33\n0 80000001 1\n");
    assert(sm_read_compressed(fp, &a));
    assert(a->nrows == 1 && a->ncols == 3);
    assert(sm_find(a, 0, 0) && sm_find(a, 0, 31) && sm_find(a, 0, 32));
    sm_free(a);
    fclose(fp);
}

static void test_symbolic_reader(void)
{
    static const char *invalid[] = {"0 missing ;", "0 ; label", ""};
    pPLA pla = new_PLA();
    char word[ESPRESSO_WORD_SIZE];
    symbolic_t *symbols;
    size_t i;
    FILE *fp;
    for (i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        fp = input(invalid[i]);
        assert(!read_symbolic(fp, pla, word, &symbols));
        assert(symbols == NULL);
        fclose(fp);
    }
    fp = input("0 1 ; zero one ;");
    assert(read_symbolic(fp, pla, word, &symbols));
    assert(symbols->symbolic_list_length == 2);
    assert(symbols->symbolic_label_length == 2);
    pla->symbolic = symbols;
    fclose(fp);
    free_PLA(pla);
}

static void test_pairing(void)
{
    int costs[4][4] = {{0, -2, -5, -6}, {0, 0, -4, -7},
                       {0, 0, 0, -3}, {0, 0, 0, 0}};
    int *rows[] = {costs[0], costs[1], costs[2], costs[3]};
    ppair pair;
    cube.num_binary_vars = 4;
    assert(greedy_best_cost(rows, &pair) == -5);
    assert(pair->cnt == 2);
    assert(pair->var1[0] == 1 && pair->var2[0] == 2);
    assert(pair->var1[1] == 3 && pair->var2[1] == 4);
    pair_free(pair);
    pair = pair_best_cost(rows);
    assert(pair != NULL && pair->cnt == 2);
    pair_free(pair);
}

static void test_pair_all_without_improvement(void)
{
    int inputs, full;
    for (inputs = 0; inputs <= 4; ++inputs) {
        for (full = 0; full <= 1; ++full) {
            pPLA pla = new_PLA();
            cube.num_binary_vars = inputs;
            cube.num_vars = inputs + 1;
            cube.part_size = ALLOC(int, cube.num_vars);
            cube.part_size[inputs] = 1;
            cube_setup();
            pla->F = new_cover(1);
            pla->D = new_cover(0);
            pla->R = new_cover(1);
            if (full)
                pla->F = sf_addset(pla->F, cube.fullset);
            else
                pla->R = sf_addset(pla->R, cube.fullset);
            /* Neither an empty nor a constant cover can lose a term. The
               first callback must retain a solution even without a gain. */
            pair_all(pla, 0);
            assert(pla->pair != NULL && pla->pair->cnt == inputs / 2);
            assert(pla->F != NULL && pla->F->count == full);
            assert(pla->D != NULL && pla->R != NULL);
            free_PLA(pla);
            setdown_cube();
            FREE(cube.part_size);
        }
    }
}

static void test_pla_labels_and_exact(void)
{
    pPLA pla = new_PLA();
    pcover original;
    FILE *fp = input(".i 2\n.i 4\n.o 1\n.ilb old old\n"
                     ".ilb A B\n.ob old\n.ob F\n01 1\n10 1\n.e\n");
    pla->pla_type = F_type;
    parse_pla(fp, pla);
    fclose(fp);
    assert(cube.num_binary_vars == 2);
    assert(strcmp(pla->label[1], "A") == 0);
    assert(strcmp(pla->label[4], "F") == 0);
    original = sf_save(pla->F);
    free_cover(pla->R);
    pla->R = complement(cube2list(pla->F, pla->D));
    pla->F = minimize_exact(pla->F, pla->D, pla->R, 1);
    assert(verify(pla->F, original, pla->D) == 0);
    free_cover(original);
    free_PLA(pla);
    setdown_cube();
    FREE(cube.part_size);
}

static void test_cpu_limit(void)
{
#ifndef _WIN32
    struct rlimit before, after;
    assert(getrlimit(RLIMIT_CPU, &before) == 0);
    set_time_limit(3600);
    assert(getrlimit(RLIMIT_CPU, &after) == 0);
    assert(before.rlim_max == after.rlim_max);
    assert(after.rlim_cur == (before.rlim_max == RLIM_INFINITY ||
                             before.rlim_max > 3600 ? 3600 : before.rlim_max));
    assert(setrlimit(RLIMIT_CPU, &before) == 0);
#endif
}

static void test_mapped_labels(void)
{
    pPLA pla;
    FILE *fp = input(".i 2\n.o 1\n.symbolic 0 1 ; zero one two three ;\n"
                     "01 1\n10 1\n.e\n");
    assert(read_pla(fp, 0, 0, F_type, &pla) == 1);
    fclose(fp);
    assert(strcmp(pla->label[0], "zero") == 0);
    assert(strcmp(pla->label[3], "three") == 0);
    assert(pla->symbolic->symbolic_label->label == NULL);
    free_PLA(pla);
    setdown_cube();
    FREE(cube.part_size);

    pla = new_PLA();
    pla->pla_type = F_type;
    fp = input(".i 2\n.o 1\n.ilb DONT_CARE A\n.ob F\n01 1\n10 1\n.e\n");
    parse_pla(fp, pla);
    fclose(fp);
    map_dcset(pla);
    assert(cube.num_binary_vars == 1);
    assert(strcmp(pla->label[1], "A") == 0);
    free_PLA(pla);
    setdown_cube();
    FREE(cube.part_size);
}

int main(int argc, char **argv)
{
    if (argc == 2) {
        pPLA pla = new_PLA();
        FILE *fp = input(argv[1]);
        parse_pla(fp, pla);
        fclose(fp);
        free_PLA(pla);
        if (cube.fullset != NULL)
            setdown_cube();
        FREE(cube.part_size);
        sf_cleanup();
        return 0;
    }
    test_set_readers();
    test_set_reader_row_limits();
    test_matrix_readers();
    test_symbolic_reader();
    test_pairing();
    test_pair_all_without_improvement();
    test_pla_labels_and_exact();
    test_mapped_labels();
    test_cpu_limit();
    sf_cleanup();
    sm_cleanup();
    return 0;
}
