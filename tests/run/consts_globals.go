package main

import "fmt"

const (
	A    = 3
	B    = A * 4
	Name = "mini" + "go"
	On   = A < B
)

var (
	total int
	label = Name + "!"
	limit = B + 1
)

type Acc struct{ n int }

var acc Acc
var accp = &acc

func add(n int) {
	total += n
	accp.n++
}

func main() {
	for i := 0; i < limit; i++ {
		add(i)
	}
	fmt.Println(A, B, Name, On, label, limit, total, acc.n)
}
