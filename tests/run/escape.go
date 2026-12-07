package main

import "fmt"

func counter() *int {
	n := 0
	return &n
}

func incr(p *int) {
	*p = *p + 1
}

func main() {
	c := counter()
	incr(c)
	incr(c)
	d := counter()
	incr(d)
	fmt.Println(*c, *d)

	total := 0
	p := &total
	for i := 1; i <= 4; i++ {
		*p += i
	}
	fmt.Println(total)

	q := new(int)
	*q = 3
	r := q
	*r *= 7
	fmt.Println(*q)
}
